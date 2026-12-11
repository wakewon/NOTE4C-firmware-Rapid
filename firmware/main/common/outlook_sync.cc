#include "outlook_sync.h"
#include "spiffs_writer.h"
#include "agenda_settings.h"
#include "sync_policy.h"
#include "official_todos.h"
#include "board.h"
#include "voice_contract.h"
#include "outlook_calendar.h"
#include "almanac.h"
#include "time_zone.h"
#include <esp_random.h>
#include "sdkconfig.h"
#include <cJSON.h>
#include <esp_attr.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_spiffs.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>
#include <unistd.h>
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include <hal/usb_serial_jtag_ll.h>
#endif
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <memory>
#include <mutex>

namespace outlook {
namespace {
constexpr char kAuth[] = "https://login.microsoftonline.com/consumers/oauth2/v2.0/";
constexpr char kScope[] = "https%3A%2F%2Fgraph.microsoft.com%2FCalendars.ReadWrite%20offline_access";
constexpr const char* kFiles[] = {"/spiffs/outlook-a.dat", "/spiffs/outlook-b.dat"};
constexpr int64_t kSecond = 1000000;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
std::mutex mutex;
std::string client_id, refresh, message;
std::string session_access;
int64_t access_until = 0;
std::string verification_uri;
bool login_active = false, audit_requested = false;
Events cached;
std::vector<std::string> legacy_keys;
RTC_DATA_ATTR FetchReport last_report{};
RTC_DATA_ATTR uint32_t history_cursor=0;
RTC_DATA_ATTR bool last_sync_failed = false;
Subscriptions subscriptions;
std::string last_command, last_job, write_state, written_id;
Outbox outbox;
std::string active_job;
uint32_t subscription_generation = 0;
bool QueueDue() {
    return std::any_of(outbox.begin(),outbox.end(),[](const auto& e){return e.issue.empty();});
}
int active_slot = -1;
bool loaded = false;
std::atomic<bool> running{false};
std::atomic<uint32_t> revision{0};
int64_t requested_until = 0;
// Civil epoch survives deep sleep. Cap the comparison if SNTP corrects the RTC.
RTC_DATA_ATTR int64_t retry_after = 0;
RTC_DATA_ATTR agenda::SyncBackoff backoff{};
RTC_DATA_ATTR int64_t throttle_until = 0;
RTC_DATA_ATTR char last_failure[144]{};
// Quick tries after a transient failure (sync_policy.h). While one is pending
// Busy() stays true, so the link, the scheduled session and the awake device
// wait for it; the hold ends on its own if the try cannot start (link gone).
agenda::QuickRetry quick_retry;
std::atomic<int64_t> retry_hold_until_us{0};

bool CalendarDue(int64_t now) {
    return now >= throttle_until && backoff.Due(now, retry_after, agenda::calendar_interval);
}

struct Nvs {
    nvs_handle_t h = 0;
    explicit Nvs(nvs_open_mode_t mode) { nvs_open("outlook", mode, &h); }
    ~Nvs() {
        if (h) nvs_close(h);
    }
};

bool ReadSnapshot(int slot, std::string& data) {
    std::unique_ptr<FILE, decltype(&fclose)> file(fopen(kFiles[slot], "rb"), fclose);
    if (!file || fseek(file.get(), 0, SEEK_END)) return false;
    long size = ftell(file.get());
    if (size < 2 || size > 512 * 1024 || fseek(file.get(), 0, SEEK_SET)) return false;
    data.resize(size);
    return fread(data.data(), 1, size, file.get()) == size_t(size);
}
bool LoadCache() {
    if (loaded || active_slot < 0) return true;
    if (!esp_spiffs_mounted("assets")) return false;
    std::string data;
    if (!ReadSnapshot(active_slot, data)) return false;
    const auto split = data.find('\n');
    Subscriptions saved;
    if (split != data.npos && !DecodeSubscriptions(data.substr(0, split), saved)) return false;
    const auto second = split == data.npos ? data.npos : data.find('\n', split + 1);
    Outbox restored;
    if (second != data.npos && !DecodeOutbox(data.substr(split + 1, second - split - 1), restored)) return false;
    loaded = Decode(split == data.npos ? data : data.substr((second == data.npos ? split : second) + 1), cached);
    if (loaded) outbox = std::move(restored);
    if (loaded) {
        for (auto& source : saved.sources)
            if (source.role == 2) source.role = 1;
        for (auto& event : cached) {
            event.labels.clear();
            event.done = false;
            event.completed_date = 0;
        }
        subscriptions = std::move(saved);
        // Older firmware dropped finished appointments on the next fetch. An ID from
        // the previous generation is only a hint: Graph must return it again.
        if (second == data.npos && ReadSnapshot(1 - active_slot, data)) {
            Events prior;
            const auto pos = data.rfind('\n');
            if (Decode(pos == data.npos ? data : data.substr(pos + 1), prior))
                for (auto& e : prior)
                    if (!e.done && !e.holiday && !e.reference) legacy_keys.push_back(std::move(e.key));
        }
    }
    return loaded;
}

bool InstallLocked(Events next, Subscriptions prefs, Outbox* changed = nullptr) {
    if (!LoadCache()) return false;
    if (!changed && active_slot >= 0 && next == cached && subscriptions == prefs) return true;
    auto data = Encode(next);
    if (data.empty() || !esp_spiffs_mounted("assets")) return false;
    const auto meta = EncodeSubscriptions(prefs);
    if (meta.empty()) return false;
    const auto journal = EncodeOutbox(changed ? *changed : outbox);
    if (journal.empty()) return false;
    data = meta + "\n" + journal + "\n" + data;
    if (data.size() > 512 * 1024) return false;
    int slot = active_slot == 0 ? 1 : 0;
    FILE* f = fopen(kFiles[slot], "wb");
    if (!f) return false;
    bool ok = spiffs_io::WriteBlocks(f, data.data(), data.size()) && !fflush(f) && !fsync(fileno(f));
    if (fclose(f) || !ok) return false;
    // NVS publishes the slot only after the entire inactive file is durable.
    Nvs store(NVS_READWRITE);
    if (!store.h || nvs_set_u8(store.h, "slot", slot) || nvs_commit(store.h)) return false;
    active_slot = slot;
    if (changed) outbox = std::move(*changed);
    cached = std::move(next);
    subscriptions = std::move(prefs);
    loaded = true;
    ++revision;
    return true;
}

bool SaveRefresh(const std::string& token) {
    std::lock_guard lock(mutex);
    if (token == refresh) return true;
    Nvs store(NVS_READWRITE);
    if (!store.h || token.empty() || token.size() > 8192 ||
        nvs_set_blob(store.h, "refresh", token.data(), token.size()) || nvs_commit(store.h))
        return false;
    refresh = token;
    return true;
}

std::string FormValue(const std::string& s) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
            out += c;
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

struct Response {
    int status = 0;
    std::string body;
};
Response Http(const std::string& url, const std::string& form = {}, const std::string& access = {},
              const std::string& zone = {}, esp_http_client_method_t method = HTTP_METHOD_GET,
              const std::string& match = {}) {
    esp_http_client_config_t cfg{};
    cfg.url = url.c_str();
    cfg.method = (access.empty() && !form.empty()) ? HTTP_METHOD_POST : method;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_redirect = true;
    cfg.max_authorization_retries = -1;
    cfg.timeout_ms = 12000;
    cfg.buffer_size_tx = 4096;
    auto* c = esp_http_client_init(&cfg);
    if (!c) return {};
    std::unique_ptr<esp_http_client, decltype(&esp_http_client_cleanup)> client(c, esp_http_client_cleanup);
    if ((!form.empty() &&
         esp_http_client_set_header(
             c, "Content-Type", access.empty() ? "application/x-www-form-urlencoded" : "application/json")) ||
        (!access.empty() && esp_http_client_set_header(c, "Authorization", ("Bearer " + access).c_str())) ||
        (!match.empty() && esp_http_client_set_header(c, "If-Match", match.c_str())) ||
        (!zone.empty() &&
         esp_http_client_set_header(c, "Prefer", ("outlook.timezone=\"" + zone + "\"").c_str())))
        return {};
    int64_t deadline = esp_timer_get_time() + 20 * kSecond;
    if (esp_http_client_open(c, form.size()) != ESP_OK) return {};
    for (size_t pos = 0; pos < form.size();) {
        int n = esp_http_client_write(c, form.data() + pos, form.size() - pos);
        if (n <= 0 || esp_timer_get_time() > deadline) return {};
        pos += n;
    }
    constexpr long limit = 96 * 1024;
    auto size = esp_http_client_fetch_headers(c);
    if (size < 0 || size > limit) return {};
    Response r{esp_http_client_get_status_code(c), {}};
    if (r.status == 204) return r;
    if (size > 0) r.body.reserve(size);
    char buf[1024];
    while (esp_timer_get_time() < deadline) {
        int n = esp_http_client_read(c, buf, sizeof(buf));
        if (n < 0 || r.body.size() + n > limit) break;
        if (!n) {
            if (esp_http_client_is_complete_data_received(c)) return r;
            break;
        }
        r.body.append(buf, n);
    }
    return {};
}

bool Transient(int status) { return status == 0 || status == 408 || status == 429 || status >= 500; }

// Retry idempotent reads and OAuth requests after a transport failure.
Response RequestWithRetry(const std::string& url, const std::string& form = {},
                          const std::string& access = {}, const std::string& zone = {}) {
    auto response = Http(url, form, access, zone);
    if (response.status == 0 || response.status == 502 || response.status == 503 || response.status == 504) {
        vTaskDelay(pdMS_TO_TICKS(1500));
        response = Http(url, form, access, zone);
    }
    return response;
}

std::string Field(const cJSON* obj, const char* name) {
    auto v = cJSON_GetObjectItemCaseSensitive(obj, name);
    return cJSON_IsString(v) ? v->valuestring : "";
}
int Seconds(const cJSON* obj, const char* name) {
    auto v = cJSON_GetObjectItemCaseSensitive(obj, name);
    return cJSON_IsNumber(v) ? v->valueint : 0;
}
void SetStatus(std::string s) {
    std::lock_guard lock(mutex);
    message = std::move(s);
}

bool Token(const Response& r, std::string& access, std::string& error) {
    Json obj(cJSON_Parse(r.body.c_str()), cJSON_Delete);
    if (r.status != 200) {
        error = Field(obj.get(), "error");
        if (error.empty()) error = r.status ? "微软服务 " + std::to_string(r.status) : "网络请求失败";
        return false;
    }
    access = Field(obj.get(), "access_token");
    auto rotated = Field(obj.get(), "refresh_token");
    if (access.empty() || (rotated.empty() && refresh.empty())) {
        error = "登录响应不完整";
        return false;
    }
    if (!rotated.empty() && !SaveRefresh(rotated)) {
        error = "登录凭据保存失败";
        return false;
    }
    const int lifetime = Seconds(obj.get(), "expires_in");
    if (lifetime > 90) {
        session_access = access;
        access_until = esp_timer_get_time() + (std::min(lifetime, 3600) - 60) * kSecond;
    }
    return true;
}

bool Login(std::string& access, std::string& error) {
    const std::string common = "client_id=" + client_id + "&scope=" + kScope;
    auto r = RequestWithRetry(std::string(kAuth) + "devicecode", common);
    Json flow(cJSON_Parse(r.body.c_str()), cJSON_Delete);
    auto code = Field(flow.get(), "device_code"), user = Field(flow.get(), "user_code");
    const int lifetime = Seconds(flow.get(), "expires_in");
    if (r.status != 200 || code.empty() || user.empty() || lifetime <= 0) {
        error = r.status ? "请检查应用ID与公共客户端" : "无法连接微软";
        return false;
    }
    const auto uri = Field(flow.get(), "verification_uri");
    if (!uri.starts_with("https://") || uri.size() > 120) {
        error = "微软验证网址无效";
        return false;
    }
    {
        std::lock_guard lock(mutex);
        verification_uri = uri;
        message = "登录码 " + user;
    }
    int delay = std::clamp(Seconds(flow.get(), "interval"), 1, 60);
    int64_t stop = esp_timer_get_time() + std::min(lifetime, 900) * kSecond;
    while (esp_timer_get_time() + delay * kSecond < stop) {
        vTaskDelay(pdMS_TO_TICKS(delay * 1000));
        auto response = Http(
            std::string(kAuth) + "token",
            "client_id=" + client_id +
                "&grant_type=urn:ietf:params:oauth:grant-type:device_code&device_code=" + FormValue(code));
        // Keep the device code alive across connection timeouts. Starting a
        // second flow would strand a consent already in progress in the browser.
        if (Transient(response.status)) {
            delay = std::min(60, delay * 2);
            continue;
        }
        if (Token(response, access, error)) {
            error.clear();
            return true;
        }
        if (error == "slow_down")
            delay += 5;
        else if (error != "authorization_pending") {
            if (error == "authorization_declined") error = "已取消登录";
            return false;
        }
    }
    error = "登录码已过期";
    return false;
}

// All pages of a calendarView snapshot share one TLS session to Microsoft Graph.
class GraphReader {
   public:
    explicit GraphReader(const std::string& token) {
        esp_http_client_config_t config{};
        config.url = "https://graph.microsoft.com/";
        config.crt_bundle_attach = esp_crt_bundle_attach;
        config.disable_auto_redirect = true;
        config.max_authorization_retries = -1;
        config.buffer_size_tx = 4096;
        config.timeout_ms = 12000;
        config.event_handler = OnEvent;
        config.user_data = this;
        client_ = esp_http_client_init(&config);
        if (client_ && esp_http_client_set_header(client_, "Authorization", ("Bearer " + token).c_str())) {
            esp_http_client_cleanup(client_);
            client_ = nullptr;
        }
    }
    ~GraphReader() {
        if (client_) esp_http_client_cleanup(client_);
    }
    std::string failure;
    int retry_seconds = 0;
    Response Read(const std::string& url, const std::string& zone, int64_t deadline) {
        failure.clear();
        if (!client_ || !url.starts_with("https://graph.microsoft.com/v1.0/") ||
            esp_http_client_set_url(client_, url.c_str()) ||
            esp_http_client_set_header(client_, "Prefer", ("outlook.timezone=\"" + zone + "\"").c_str()))
            return {};
        bool retrying = false;
        for (;;) {
            const auto remaining = (deadline - esp_timer_get_time()) / 1000;
            if (remaining <= 0) { failure = "日历读取超时"; return {}; }
            esp_http_client_set_timeout_ms(client_, static_cast<int>(std::min<int64_t>(retrying ? 20000 : 12000, remaining)));
            data_.clear();
            overflow_ = false;
            const auto err = esp_http_client_perform(client_);
            const bool complete = err == ESP_OK && esp_http_client_is_complete_data_received(client_);
            const int status = esp_http_client_get_status_code(client_);
            if (overflow_) failure = "日历单页超过容量";
            else if (err == ESP_ERR_HTTP_CONNECT) failure = "无法连接日历服务";
            else if (err == ESP_ERR_HTTP_EAGAIN) failure = "日历响应超时";
            else if (err == ESP_ERR_HTTP_READ_TIMEOUT || err == ESP_ERR_TIMEOUT) failure = "日历读取超时";
            else if (!complete) failure = "日历连接中断或响应不完整";
            const bool temporary = !complete || status == 502 || status == 503 || status == 504;
            if (complete && !overflow_ && (!temporary || !reconnects_left_ || retry_seconds))
                return {status, std::move(data_)};
            const char* stage = url.find("/calendarView?") != std::string::npos ? "events" :
                                url.find("/calendars?") != std::string::npos ? "directory" : "event";
            printf("Graph GET failed stage=%s err=%d http=%d complete=%d overflow=%d bytes=%u\n",
                   stage, int(err), status, complete, overflow_, unsigned(data_.size()));
            esp_http_client_close(client_);
            if (overflow_ || !reconnects_left_ || retry_seconds || deadline - esp_timer_get_time() < 2 * kSecond) {
                if (complete && !overflow_) return {status, std::move(data_)};
                return {};
            }
            // Two reconnects for the entire calendar snapshot. A kept-alive
            // Graph connection sometimes stops answering mid-snapshot (seen
            // after a boot: one read sat 12 s, the reconnect finished in 2 s);
            // a second stall used to fail the whole sync.
            --reconnects_left_;
            retrying = true;
            vTaskDelay(pdMS_TO_TICKS(750));
            failure.clear();
        }
    }

   private:
    static esp_err_t OnEvent(esp_http_client_event_t* event) {
        if (event->event_id == HTTP_EVENT_ON_HEADER && event->header_key && event->header_value &&
            !strcasecmp(event->header_key, "Retry-After")) {
            char* end = nullptr;
            const long seconds = strtol(event->header_value, &end, 10);
            if (end != event->header_value && !*end && seconds > 0)
                static_cast<GraphReader*>(event->user_data)->retry_seconds = std::min<long>(seconds, INT32_MAX);
        }
        if (event->event_id == HTTP_EVENT_ON_DATA) {
            auto& self = *static_cast<GraphReader*>(event->user_data);
            if (event->data_len < 0 || self.data_.size() + event->data_len > 96 * 1024)
                self.overflow_ = true;
            else if (!self.overflow_)
                self.data_.append(static_cast<const char*>(event->data), event->data_len);
        }
        return ESP_OK;
    }
    esp_http_client_handle_t client_{};
    std::string data_;
    bool overflow_ = false;
    int reconnects_left_ = 2;
};

bool WritableDestination(const Source& s) {
    return s.primary && (s.role == 1 || s.role == 4) && s.writable;
}

void Worker(void* arg) {
    // Mutations of the client ID and removal are excluded while running.
    bool manual = arg != nullptr;
    std::string access, error;
    // The HTTP status behind `error` when a request caused it (0 = no response),
    // which tells a transient failure from one a retry cannot fix.
    int failed_status = -1;
    const char* stage = "";
    const int64_t started_us = esp_timer_get_time();
    if (!refresh.empty() && esp_timer_get_time() < access_until) {
        access = session_access;
    } else if (!refresh.empty()) {
        const auto r = RequestWithRetry(std::string(kAuth) + "token", "client_id=" + client_id +
                                                                      "&grant_type=refresh_token&scope=" + kScope +
                                                                      "&refresh_token=" + FormValue(refresh));
        if (!Token(r, access, error)) {
            failed_status = r.status;
            stage = "token";
        }
        if (error == "invalid_grant" || error == "interaction_required") {
            error = "请在同步设置解绑再登录";
        }
    } else if (manual)
        Login(access, error);
    Mutation edit;
    uint32_t generation;
    bool audit = false;
    Subscriptions prefs;
    {
        std::lock_guard lock(mutex);
        if (!LoadCache()) error = "日历缓存无法读取";
        prefs = subscriptions;
        audit = audit_requested;
        audit_requested = false;
        generation = subscription_generation;
        if (!audit) {
            auto it = std::find_if(outbox.begin(), outbox.end(),
                                   [](const auto& e) { return !e.confirmed && e.issue.empty(); });
            if (it != outbox.end() && error.empty()) {
                edit = it->change;
                if (!it->attempted) {
                    auto next = outbox;
                    next[static_cast<size_t>(it - outbox.begin())].attempted = true;
                    if (!InstallLocked(cached, subscriptions, &next)) error = "未能保存日历发送状态";
                }
                if (error.empty()) active_job = edit.job;
            }
        }
    }
    if (access.empty() && error.empty()) error = "缺少日历访问凭据";
    bool wrote = false;
    if (!edit.op.empty() && error.empty() && !access.empty()) {
        const auto method = edit.op == "create"   ? HTTP_METHOD_POST
                            : edit.op == "update" ? HTTP_METHOD_PATCH
                                                  : HTTP_METHOD_DELETE;
        const auto r = Http(EventUrl(edit.key, edit.calendar), edit.payload, access, "UTC", method, edit.etag);
        wrote = r.status == (edit.op == "create" ? 201 : edit.op == "delete" ? 204 : 200);
        if (edit.op == "delete" && (r.status == 404 || r.status == 410)) wrote = true;
        if (r.status == 401) access_until = 0;
        const bool permanent =
            r.status >= 400 && r.status < 500 && r.status != 401 && r.status != 408 && r.status != 429;
        if (wrote || permanent) {
            std::lock_guard lock(mutex);
            auto next = outbox;
            auto it =
                std::find_if(next.begin(), next.end(), [&](const auto& e) { return e.change.job == edit.job; });
            if (it != next.end()) {
                it->confirmed = wrote;
                if (wrote && edit.op == "create") {
                    Json saved(cJSON_Parse(r.body.c_str()), cJSON_Delete);
                    it->cloud_key = Field(saved.get(), "id");
                    if (it->cloud_key.empty()) {
                        it->confirmed = false;
                        error = "云端未返回日程编号，等待核对";
                    }
                } else if (!wrote) {
                    it->issue = r.status == 412 || r.status == 404
                                    ? "云端日程已更改，请核对"
                                    : "Outlook 未接受此项 HTTP " + std::to_string(r.status);
                }
                if (!InstallLocked(cached, subscriptions, &next)) error = "日历回执未能保存";
            }
        } else {
            error = r.status ? "日历写入待重试 HTTP " + std::to_string(r.status) : "日历写入未获响应，设备会再试";
            failed_status = r.status;
            stage = "write";
        }
    }
    bool missing_destination = false;
    int service_delay = 0;
    std::vector<planner::Task> drafts;
    size_t delivered = 0;
    const int64_t deadline = esp_timer_get_time() + 100 * kSecond;
    if (error.empty() && !access.empty()) {
        SetStatus("同步中");
        const auto now = time(nullptr);
        struct tm t{};
        localtime_r(&now, &t);
        Events events;
        GraphReader reader(access);
        auto get = [&](const std::string& url, const std::string& zone) -> std::string {
            if (esp_timer_get_time() >= deadline) {
                error = "同步超时";
                return {};
            }
            auto r = reader.Read(url, zone, deadline);
            service_delay = reader.retry_seconds;
            if (r.status == 200) return std::move(r.body);
            if ((r.status == 404 || r.status == 410) && url.find("/events/") != std::string::npos &&
                url.find("?$select=id,subject,") != std::string::npos)
                return R"({"isCancelled":true})";
            if (r.status == 401) access_until = 0;
            failed_status = r.status;
            stage = "read";
            error = r.status == 429          ? "日历服务限流"
                    : r.status               ? "日历服务 HTTP " + std::to_string(r.status)
                    : reader.failure.empty() ? "日历请求未能启动"
                                             : reader.failure;
            return {};
        };
        // Fetch without the store lock. The generation check below preserves subscriptions edited during the request.
        FetchReport report;
        Events tracked;
        if (!audit) {
            std::lock_guard lock(mutex);
            for (const auto& e : cached)
                if (!e.reference && !e.holiday && !planner::HiddenCalendar(e.key)) tracked.push_back(e);
            for (const auto& q : outbox) {
                if (q.change.op != "create" || !q.confirmed || q.cloud_key.empty()) continue;
                auto e = q.preview;
                e.key = q.cloud_key;
                e.awaiting_readback = true;
                e.source = q.change.calendar;
                if (e.source.empty()) {
                    const auto dest = std::find_if(prefs.sources.begin(),prefs.sources.end(),[](const auto& c){return c.primary;});
                    if (dest != prefs.sources.end()) e.source=dest->id;
                }
                tracked.push_back(std::move(e));
            }
            for (const auto& key : legacy_keys) {
                Event e;
                e.key = key;
                tracked.push_back(std::move(e));
            }
            // Keep bindings from an older version even when its view already hid the row.
            std::vector<planner::Task> rows;
            if (planner::ReadSyncRows(rows)) {
                for (const auto& t : rows) {
                    if (t.cal_scope || t.calendar != planner::CalendarLink::Linked || t.event_key.empty() ||
                        t.kind == planner::ItemKind::Holiday || t.auto_purge ||
                        agenda::Expired(t, planner::Today()) ||
                        std::any_of(tracked.begin(), tracked.end(),
                                    [&](const auto& e) { return e.key == t.event_key; }))
                        continue;
                    Event e;
                    e.key = t.event_key;
                    tracked.push_back(std::move(e));
                }
            }
        }
        if (audit) {
            // Read the complementary calendars without publishing a snapshot or processing drafts.
            prefs.months = 1;
            prefs.days = 0;
            prefs.chosen = true;
            for (auto& source : prefs.sources) source.role = source.role ? 0 : 1;
            auto count = [](const Source& source, int items) {
                // A physical diagnostic prints calendar names and counts only.
                const auto name = planner::DisplayTitle(source.name);
                printf("Calendar audit source: %d %s\n", items, name.c_str());
            };
            if (Fetch(get, planner::Today(), events, error, &prefs, time_zone::OffsetMinutes(),
                      planner::LocalMinute(), &report, count))
                printf("Calendar audit: %d %d calendars=%d selected=%d received=%d kept=%d\n", report.first,
                       report.until, report.calendars, report.subscribed, report.returned, report.kept);
        } else if (Fetch(get, (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday, events, error, &prefs,
                         time_zone::OffsetMinutes(), t.tm_hour * 60 + t.tm_min, &report, {}, tracked,
                         history_cursor)) {
            std::vector<planner::Task> bindings;
            if (!planner::ReadSyncRows(bindings)) error = "日程关联读取失败";
            for (const auto& bound : bindings) {
                if (esp_timer_get_time() >= deadline) break;
                if (bound.cal_scope || bound.calendar != planner::CalendarLink::Linked ||
                    bound.event_key.empty() || !bound.cloud_id ||
                    std::any_of(events.begin(), events.end(),
                                [&](const auto& e) { return e.key == bound.event_key; }))
                    continue;
                auto lookup = reader.Read(EventUrl(bound.event_key) + "?$select=id", "UTC", deadline);
                if (lookup.status != 200 && lookup.status != 404 && lookup.status != 410) {
                    service_delay = reader.retry_seconds;
                    failed_status = lookup.status;
                    stage = "lookup";
                    error = lookup.status ? "日历关联查询 HTTP " + std::to_string(lookup.status) : reader.failure;
                    if (error.empty()) error = "日历关联查询失败";
                    break;
                }
                if ((lookup.status == 404 || lookup.status == 410) && !planner::CalendarDeleted(bound.event_key)) {
                    error = "日历删除状态待核对";
                    break;
                }
            }
            std::lock_guard lock(mutex);
            const bool current_selection = generation == subscription_generation;
            if (current_selection && error.empty()) {
                auto remaining = outbox;
                for (const auto& q : outbox) {
                    if (!q.confirmed) continue;
                    if (q.change.op == "delete" && !planner::CalendarDeleted(q.change.key))
                        error = "日程本机清理待重试";
                    if (q.change.op != "create" || !q.preview.done) continue;
                    auto event = q.preview;
                    const auto remote = std::find_if(events.begin(), events.end(), [&](const auto& e) {
                        return e.key == q.cloud_key || e.transaction == q.change.job;
                    });
                    if (remote != events.end())
                        event = *remote;
                    else
                        event.key = q.cloud_key;
                    if (event.reference || event.holiday) continue;
                    event.done = false;
                    event.completed_date = 0;
                    std::vector<planner::Task> projected;
                    AppendToPlanner({event}, time_zone::OffsetMinutes(), projected);
                    if (!planner::CheckCalendarEvent(projected.front(), true, 0, q.preview.completed_date))
                        error = "日程完成状态待同步";
                }
                std::erase_if(remaining, [](const auto& q) { return q.confirmed; });
                if (error.empty() && !InstallLocked(std::move(events), prefs,
                                                    remaining.size() == outbox.size() ? nullptr : &remaining))
                    error = "日历缓存保存失败";
            }
            if (current_selection && error.empty()) {
                last_report = report;
                history_cursor += 3;
                legacy_keys.clear();
                std::vector<planner::Task> projected, linked;
                AppendToPlanner(cached, time_zone::OffsetMinutes(), projected);
                const auto installation = Board::GetInstance().GetUuid();
                for (auto& t : projected) {
                    const auto& e = cached[t.id - 1];
                    t.event_version = e.etag;
                    if (t.kind == planner::ItemKind::Checklist) continue;
                    t.id = 0;
                    if (e.transaction.size() == 32) {
                        char* end = nullptr;
                        const auto id = strtoul(e.transaction.c_str() + 24, &end, 16);
                        if (id && !*end && e.transaction == official::JobId(installation, id)) t.id = id;
                    }
                    linked.push_back(std::move(t));
                }
                if (!planner::ReconcileCalendar(linked, planner::AddDays(planner::Today(), -8), 0, true, true))
                    error = "日历清单缓存待重试";
            }
        }
    }
    if (audit) {
        std::lock_guard lock(mutex);
        if (!error.empty()) printf("Calendar audit failed: %s\n", error.c_str());
        message = error.empty() ? "未订阅日历核对完成" : error;
        running = false;
        return;
    }
    // Merge a fresh subscription snapshot before publishing migrated drafts.
    if (error.empty() && !access.empty() && edit.op.empty() && planner::ReadSyncRows(drafts)) {
        for (auto task : drafts) {
            using planner::CalendarLink;
            if (task.cal_scope ||
                (task.calendar != CalendarLink::Create && task.calendar != CalendarLink::Sending &&
                 task.calendar != CalendarLink::Remove))
                continue;
            if (esp_timer_get_time() >= deadline) {
                if (!delivered) error = "日历处理超时";
                break;
            }
            if (task.calendar == CalendarLink::Remove) {
                if (!agenda::PurgeAllowed(task, planner::Today())) {
                    planner::CancelPurge(task);
                    continue;
                }
                if (!planner::CalendarPurgeReady(task)) continue;
                auto r = Http(EventUrl(task.event_key) + "?$select=id,attendees,isOrganizer,type,changeKey", {},
                              access, "UTC");
                bool removed = r.status == 404;
                if (r.status == 200) {
                    Json j(cJSON_Parse(r.body.c_str()), cJSON_Delete);
                    auto attendees = cJSON_GetObjectItemCaseSensitive(j.get(), "attendees");
                    auto etag = Field(j.get(), "@odata.etag");
                    const auto& expected = task.event_version;
                    if (etag.empty() || etag != expected || Field(j.get(), "type") != "singleInstance" ||
                        !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j.get(), "isOrganizer")) ||
                        !cJSON_IsArray(attendees) || cJSON_GetArraySize(attendees)) {
                        planner::CancelPurge(task);
                        error = "会议、重复或已修改的日程已保留";
                        break;
                    }
                    auto del = Http(EventUrl(task.event_key), {}, access, "UTC", HTTP_METHOD_DELETE, etag);
                    removed = del.status == 204 || del.status == 404;
                }
                if (!removed || !planner::CalendarDeleted(task.event_key)) {
                    error = "日程清理待核对";
                    break;
                }
                if (++delivered == 4) break;
                continue;
            }
            auto dest = std::find_if(prefs.sources.begin(), prefs.sources.end(), WritableDestination);
            if (dest == prefs.sources.end()) {
                missing_destination = true;
                break;
            }  // Fetch the calendar directory before routing a draft.
            const auto job = official::JobId(Board::GetInstance().GetUuid(), task.id);
            if (job.empty()) { error = "设备标识暂不可用"; break; }
            const bool all = task.minutes < 0;
            const int end = all && !task.end_date ? planner::AddDays(task.date, 1) : task.end_date;
            const int offset = time_zone::OffsetMinutes();
            const auto request =
                "{\"op\":\"create\",\"job\":\"" + job + "\",\"type\":" + std::to_string(int(all)) +
                ",\"start\":" + std::to_string(task.date) + ",\"m\":" + std::to_string(all ? 0 : task.minutes) +
                ",\"end\":" + std::to_string(end) + ",\"n\":" + std::to_string(all ? 0 : task.end_minutes) +
                ",\"offset\":" + std::to_string(offset) + ",\"title\":" + voice::contract::JsonString(task.title) +
                "}";
            Mutation create;
            if (!PrepareMutation(request, {}, offset, create, error)) break;
            if (task.calendar == CalendarLink::Create) {
                if (!planner::UpdateCalendarLink(task, CalendarLink::Sending)) {
                    error = "日程草稿已更改";
                    break;
                }
                task.calendar = CalendarLink::Sending;
            }
            auto r = Http(EventUrl("", dest->id), create.payload, access, "UTC", HTTP_METHOD_POST);
            if (r.status != 201) {
                if (r.status == 401) access_until = 0;
                failed_status = r.status;
                stage = "draft";
                error = "Outlook 日程待重试";
                break;
            }
            Json response(cJSON_Parse(r.body.c_str()), cJSON_Delete);
            const auto key = Field(response.get(), "id");
            if (key.empty() || !planner::UpdateCalendarLink(task, CalendarLink::Linked, key)) {
                error = "日历回执待重试";
                break;
            }
            if (++delivered == 4) break;
        }
    }
    {
        std::lock_guard lock(mutex);
        last_sync_failed = !error.empty();
        const auto now = time(nullptr);
        const long elapsed_ms = static_cast<long>((esp_timer_get_time() - started_us) / 1000);
        if (last_sync_failed) {
            throttle_until = std::max<int64_t>(throttle_until, service_delay ? now + service_delay : 0);
            // No response, a timeout, a server error or an access token the
            // service stopped taking (the retry refreshes it): try again in
            // this session. A refusal, a throttle or a local error waits.
            const bool transient =
                failed_status >= 0 && failed_status != 429 && !service_delay &&
                (Transient(failed_status) || (failed_status == 401 && std::string_view(stage) != "token"));
            const int64_t quick = transient ? quick_retry.Next() : 0;
            if (quick) {
                retry_after = now + quick;
                retry_hold_until_us = esp_timer_get_time() + (quick + 20) * kSecond;
            } else {
                retry_after = std::max<int64_t>(throttle_until, backoff.Fail(now));
            }
            snprintf(last_failure, sizeof(last_failure), "%s", error.c_str());
            ESP_LOGW("Outlook", "sync failed after %ld ms at %s (HTTP %d): %s; %s retry in %lld s", elapsed_ms,
                     *stage ? stage : "local", failed_status, error.c_str(), quick ? "quick" : "backoff",
                     static_cast<long long>(retry_after - now));
        } else {
            ESP_LOGI("Outlook", "synced %u events in %ld ms", unsigned(cached.size()), elapsed_ms);
            quick_retry = {};
            backoff = {};
            throttle_until = 0;
            last_failure[0] = 0;
            retry_after = now + ((delivered || QueueDue() || generation != subscription_generation)
                                     ? 2
                                     : agenda::calendar_interval.load() * 60);
        }
        message = error.empty() ? "已同步 " + std::to_string(cached.size()) + " 项"
                  : retry_hold_until_us.load() ? "同步重试中"
                                               : error;
        if (error.empty() && cached.empty())
            message = !last_report.calendars    ? "账号未返回日历目录"
                      : !last_report.subscribed ? "未订阅任何日历"
                      : last_report.returned    ? "范围内无未结束日程"
                                                : "所选日历在范围内无日程";
        if (missing_destination && error.empty()) message = "请订阅可写的默认日历以发送草稿";
        active_job.clear();
        if (QueueDue())
            write_state = error.empty() ? "pending" : "deferred";
        else if (outbox.empty())
            write_state = error.empty() ? "saved" : "failed";
        else
            write_state = "review";
        ++revision;
        login_active = false;
        verification_uri.clear();
        running = false;
    }
}
int LocalYear(time_t now) {
    struct tm t{};
    localtime_r(&now, &t);
    return t.tm_year + 1900;
}
void AlmanacTask(void*) {
    almanac::Refresh(LocalYear(time(nullptr)), [](const std::string& url) {
        auto response = Http(url);
        if (!response.status || response.status >= 500) {
            std::string alternate = url;
            const std::string hko = "https://www.hko.gov.hk/",
                              github = "https://raw.githubusercontent.com/NateScarlet/holiday-cn/master/";
            if (url.starts_with(hko))
                alternate.replace(0, hko.size(), "https://www.weather.gov.hk/");
            else if (url.starts_with(github))
                alternate.replace(0, github.size(),
                                  "https://cdn.jsdelivr.net/gh/NateScarlet/holiday-cn@master/");
            if (alternate != url) response = Http(alternate);
        }
        ESP_LOGI("Almanac", "%s: HTTP %d, %u bytes", url.substr(url.rfind('/') + 1).c_str(), response.status,
                 unsigned(response.body.size()));
        return response.status == 200 ? std::move(response.body) : std::string{};
    });
    running = false;
    vTaskDelete(nullptr);
}
void WorkerTask(void* arg) {
    {
        std::shared_lock session(agenda::ServiceLock());
        if (!agenda::calendar_scope) {
            try {
                Worker(arg);
            } catch (const std::bad_alloc&) {
                std::lock_guard lock(mutex);
                active_job.clear();
                login_active = false;
                last_sync_failed = true;
                snprintf(last_failure, sizeof(last_failure), "可用内存不足，稍后重试");
                retry_after = backoff.Fail(time(nullptr));
                write_state = "deferred";
                ++revision;
                running = false;
            }
        } else {
            std::lock_guard lock(mutex);
            running = false;
            requested_until = 0;
            write_state = "failed";
            message = "当前日历使用 CalDAV";
        }
    }
    vTaskDelete(nullptr);
}
}  // namespace

void Init() {
    std::lock_guard lock(mutex);
    Nvs store(NVS_READONLY);
    char id[40]{};
    size_t n = sizeof(id);
    if (store.h && !nvs_get_str(store.h, "client", id, &n)) client_id = id;

    uint8_t slot;
    if (store.h && !nvs_get_u8(store.h, "slot", &slot) && slot <= 1) active_slot = slot;
    n = 0;
    if (store.h && !nvs_get_blob(store.h, "refresh", nullptr, &n) && n > 0 && n <= 8192) {
        refresh.resize(n);
        if (nvs_get_blob(store.h, "refresh", refresh.data(), &n)) refresh.clear();
    }
}

bool SetClient(const std::string& id) {
    std::unique_lock session(agenda::ServiceLock(), std::try_to_lock);
    if (!session || agenda::calendar_scope || id.size() != 36) return false;
    for (size_t i = 0; i < id.size(); ++i) {
        bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if (dash ? id[i] != '-' : !std::isxdigit(static_cast<unsigned char>(id[i]))) return false;
    }
    std::lock_guard lock(mutex);
    if (running || requested_until || !refresh.empty()) return false;
    Nvs store(NVS_READWRITE);
    if (!store.h || nvs_set_str(store.h, "client", id.c_str()) || nvs_commit(store.h)) return false;
    client_id = id;
    message.clear();
    return true;
}
bool Forget() {
    std::unique_lock session(agenda::ServiceLock(), std::try_to_lock);
    return session && agenda::DisconnectNative(true);
}
bool ClearConnection() {
    std::lock_guard lock(mutex);
    Nvs store(NVS_READWRITE);
    if (!store.h || nvs_erase_all(store.h) || nvs_commit(store.h)) return false;
    active_slot = -1;
    loaded = false;
    cached.clear();
    subscriptions = {};
    last_command.clear();
    last_job.clear();
    write_state.clear();
    written_id.clear();
    refresh.clear();
    session_access.clear();
    access_until = 0;
    last_report = {};
    last_sync_failed = false;
    last_failure[0] = 0;
    backoff = {};
    quick_retry = {};
    retry_hold_until_us = 0;
    throttle_until = 0;
    retry_after = 0;
    verification_uri.clear();
    login_active = false;
    requested_until = 0;
    client_id.clear();
    outbox.clear();
    legacy_keys.clear();
    active_job.clear();
    ++subscription_generation;
    message.clear();
    ++revision;
    bool ok = true;
    for (const char* path : kFiles)
        if (remove(path) && errno != ENOENT) ok = false;
    return ok;
}
bool Request(bool login, bool audit) {
    if (agenda::calendar_scope) {
        if (audit || login || agenda::calendar_scope == agenda::kNoService) return false;
        official::RequestSync(true);
        return true;
    }
    std::lock_guard lock(mutex);
    if (!login && throttle_until > time(nullptr)) { message = "日历服务限流，稍后再试"; return false; }
    if (login && login_active) return true;
    if (running || requested_until || client_id.empty() || (login ? !refresh.empty() : refresh.empty())) return false;
    audit_requested = audit;
    login_active = login;
    requested_until = esp_timer_get_time() + 42 * kSecond;
    message = "等待联网校时";
    return true;
}
UsbAction PollUsb() {
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    // The unbuffered IDF console owns TX only. Drain its hardware RX FIFO
    // without installing a driver or blocking the application loop.
    static std::string line;
    static bool overflow = false;
    UsbAction request = UsbAction::None;
    char buf[96];
    const int n = usb_serial_jtag_ll_read_rxfifo(reinterpret_cast<uint8_t*>(buf), sizeof(buf));
    for (int i = 0; i < n; ++i) {
        if (buf[i] == '\n' || buf[i] == '\r') {
            if (!overflow) {
                if (line.starts_with("todo bind ")) {
                    auto split = line.find(' ', 10);
                    bool ok = split != line.npos &&
                              official::Configure(line.substr(split + 1), line.substr(10, split - 10));
                    printf("Official binding: %s\n", ok ? "saved" : "rejected");
                } else if (line == "todo sync") {
                    official::RequestSync();
                    request = UsbAction::Official;
                } else if (line == "todo queue") {
                    std::vector<planner::Task> rows;
                    if (planner::ReadSyncRows(rows)) {
                        unsigned create=0, sending=0, edit=0, remove=0, clean=0;
                        for (const auto& t : rows) {
                            if (t.task_scope != agenda::reminder_scope || agenda::DeferredMigration(t)) continue;
                            using planner::Delivery;
                            switch (t.delivery) {
                                case Delivery::Create: ++create; break;
                                case Delivery::Sending: ++sending; break;
                                case Delivery::Edit: ++edit; break;
                                case Delivery::Remove: ++remove; break;
                                case Delivery::Clean: ++clean; break;
                                default: break;
                            }
                        }
                        printf("Task queue: create=%u sending=%u edit=%u remove=%u clean=%u\n",create,sending,edit,remove,clean);
                    }
                } else if (line == "todo status") {
                    printf("Official status: %s\n", official::Status().c_str());
                } else if (line.starts_with("calendar client ")) {
                    printf("Outlook: %s\n", SetClient(line.substr(16)) ? "client saved" : "client rejected");
                } else if (line == "calendar sync") {
                    request = UsbAction::Sync;
                } else if (line == "calendar web") {
                    request = UsbAction::Web;
                } else if (line == "calendar audit") {
                    request = UsbAction::Audit;
                } else if (line == "calendar coverage") {
                    std::lock_guard lock(mutex);
                    printf("Calendar coverage: %d %d calendars=%d selected=%d received=%d kept=%d\n",
                           last_report.first,last_report.until,last_report.calendars,last_report.subscribed,
                           last_report.returned,last_report.kept);
                    if (last_sync_failed) printf("Calendar retry: failures=%u seconds=%lld\n", backoff.failures,
                        static_cast<long long>(std::max<int64_t>(0, retry_after - time(nullptr))));
                } else if (line == "calendar status") {
                    printf("Outlook: %s\n", Status().c_str());
                }
            }
            overflow = false;
            line.clear();
        } else if (line.size() < 548)
            line += buf[i];
        else
            overflow = true;
    }
    return request;
#else
    return UsbAction::None;
#endif
}
std::string EditorState(bool with_events) {
    std::lock_guard lock(mutex);
    if (!LoadCache()) return {};
    Json root(cJSON_CreateObject(), cJSON_Delete);
    if (!root || !cJSON_AddStringToObject(root.get(), "job", last_job.c_str()) ||
        !cJSON_AddStringToObject(root.get(), "result", write_state.c_str()) ||
        !cJSON_AddStringToObject(root.get(), "id", written_id.c_str()) ||
        !cJSON_AddStringToObject(root.get(), "message",
                                 message.starts_with("登录码") ? "等待微软登录" : message.c_str()) ||
        !cJSON_AddNumberToObject(root.get(), "offset", time_zone::OffsetMinutes()) ||
        !cJSON_AddBoolToObject(root.get(), "linked", !refresh.empty()))
        return {};
    if (!cJSON_AddNumberToObject(root.get(),"epoch",time(nullptr)) || !cJSON_AddNumberToObject(root.get(),"revision",Revision()) ||
        !cJSON_AddBoolToObject(root.get(),"running",running.load())) return {};
    auto jobs = cJSON_AddArrayToObject(root.get(),"outbox");
    if (!jobs) return {};
    for (const auto& e : outbox) {
        auto* row = cJSON_CreateObject();
        if (!row || !cJSON_AddItemToArray(jobs,row) ||
            !cJSON_AddStringToObject(row,"job",e.change.job.c_str()) ||
            !cJSON_AddStringToObject(row,"op",e.change.op.c_str()) ||
            !cJSON_AddStringToObject(row,"key",e.preview.key.c_str()) ||
            !cJSON_AddStringToObject(row,"title",e.preview.title.c_str()) ||
            !cJSON_AddStringToObject(row,"issue",e.issue.c_str()) ||
            !cJSON_AddBoolToObject(row,"confirmed",e.confirmed) ||
            !cJSON_AddBoolToObject(row,"attempted",e.attempted) ||
            !cJSON_AddBoolToObject(row,"active",e.change.job==active_job)) return {};
    }
    if (with_events) {
        const auto year = LocalYear(time(nullptr));
        if (!cJSON_AddNumberToObject(root.get(), "fold_cutoff", planner::AddDays(planner::Today(), -3))) return {};
        cJSON_AddNumberToObject(root.get(), "publicYear", year);
        cJSON_AddBoolToObject(root.get(), "publicBundled", almanac::HasBundledYear(year));
        cJSON_AddNumberToObject(root.get(), "publicCoverage", almanac::Coverage(year));
        cJSON_AddBoolToObject(root.get(), "sync_failed", last_sync_failed);
        if (last_sync_failed) cJSON_AddStringToObject(root.get(), "sync_error", last_failure);
        if (last_report.first) {
            const auto& r = last_report;
            const std::string coverage = std::to_string(r.first) + " 至 " +
                std::to_string(planner::AddDays(r.until, -1)) + " · 已查 " + std::to_string(r.subscribed) +
                "/" + std::to_string(r.calendars) + " 个日历 · 返回 " + std::to_string(r.returned) +
                " 项，范围内 " + std::to_string(r.kept) + " 项";
            cJSON_AddStringToObject(root.get(), "coverage", coverage.c_str());
        }
        const auto meta = EncodeSubscriptions(subscriptions);
        if (meta.empty() || !cJSON_AddRawToObject(root.get(), "subscriptions", meta.c_str())) return {};
        std::vector<planner::Task> rows;
        uint32_t version = 0;
        if (!planner::ReadTasks(rows,&version) || !cJSON_AddNumberToObject(root.get(),"planner_revision",version))
            return {};
        Events visible = agenda::calendar_scope ? Events{} : WithLocalChanges(cached,outbox);
        std::erase_if(visible, [](const Event& e) { return planner::HiddenCalendar(e.key); });
        for (auto& e : visible) {
            auto item = std::find_if(rows.begin(),rows.end(),[&](const auto& t){return t.event_key == e.key;});
            if (item != rows.end() && !e.reference && !e.holiday) {
                e.done = item->done;
                e.completed_date = item->completed_date;
            }
        }
        const auto events = Encode(visible);
        if (events.empty() || !cJSON_AddRawToObject(root.get(), "events", events.c_str())) return {};
    }
    std::unique_ptr<char, decltype(&cJSON_free)> data(cJSON_PrintUnformatted(root.get()), cJSON_free);
    return data ? data.get() : "";
}
bool CheckEvent(const std::string& key, bool done, uint32_t expected_revision) {
    if (agenda::calendar_scope) return false;
    std::lock_guard lock(mutex);
    if (key.empty() || !LoadCache() || (expected_revision && planner::Revision() != expected_revision))
        return false;
    const auto draft = std::find_if(outbox.begin(), outbox.end(), [&](const auto& q) {
        return q.change.op == "create" && q.preview.key == key;
    });
    if (draft != outbox.end()) {
        if (draft->preview.reference || draft->preview.holiday) return false;
        if (draft->preview.done == done) return true;
        auto next = outbox;
        auto& preview = next[static_cast<size_t>(draft - outbox.begin())].preview;
        preview.done = done;
        preview.completed_date = done ? planner::Today() : 0;
        return InstallLocked(cached, subscriptions, &next);
    }
    auto it = std::find_if(cached.begin(), cached.end(), [&](const auto& e) { return e.key == key; });
    if (it == cached.end() || it->reference || it->holiday) return false;
    std::vector<planner::Task> event;
    AppendToPlanner({*it}, time_zone::OffsetMinutes(), event);
    return planner::CheckCalendarEvent(event.front(), done, expected_revision);
}

bool Submit(const std::string& json, std::string& error) {
    std::shared_lock session(agenda::ServiceLock(), std::try_to_lock);
    if (!session) {
        error = "正在更换同步配置，请稍后保存";
        return false;
    }
    if (agenda::calendar_scope) {
        error = "当前未启用 Outlook 日历";
        return false;
    }
    std::lock_guard lock(mutex);
    if (!LoadCache()) {
        error = "日历缓存读取失败";
        return false;
    }
    Json input(cJSON_ParseWithOpts(json.c_str(), nullptr, true), cJSON_Delete);
    const auto op = Field(input.get(), "op"), job = Field(input.get(), "job");
    if (op == "withdraw") {
        auto next = outbox;
        auto it = std::find_if(next.begin(), next.end(), [&](const auto& e) { return e.change.job == job; });
        if (it == next.end() || active_job == job ||
            ((it->attempted || it->confirmed) && it->issue.empty() &&
             !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(input.get(), "accept_uncertain")))) {
            error = "日程状态已更新，请重新查看";
            return false;
        }
        next.erase(it);
        if (!InstallLocked(cached, subscriptions, &next)) {
            error = "未能保存更改";
            return false;
        }
        last_command.clear();
        write_state = outbox.empty() ? "saved" : QueueDue() ? "pending" : "review";
        return true;
    }
    for (const auto& existing : outbox)
        if (existing.change.job == job) {
            if (existing.request == json) return true;
            error = "请求号已使用";
            return false;
        }
    if (json == last_command) return true;
    if (refresh.empty()) {
        error = "请在同步设置中连接 Outlook 账号";
        return false;
    }
    QueuedEdit entry;
    if (!PrepareMutation(json, cached, time_zone::OffsetMinutes(), entry.change, error, &entry.preview))
        return false;
    auto& m = entry.change;
    if (m.op == "subscriptions") {
        auto prefs = subscriptions;
        if (!SelectSubscriptions(json, prefs) ||
            std::any_of(prefs.sources.begin(), prefs.sources.end(), [](const Source& s) { return s.role == 2; })) {
            error = "订阅目录有变化，请重新打开";
            return false;
        }
        if (!InstallLocked(cached, prefs)) {
            error = "订阅未能保存到设备";
            return false;
        }
        ++subscription_generation;
    } else if (m.op != "sync") {
        if (outbox.size() >= kOutboxLimit) {
            error = "设备已有 32 笔日历变更，待同步后可继续添加";
            return false;
        }
        if (m.op == "create") {
            const auto source =
                std::find_if(subscriptions.sources.begin(), subscriptions.sources.end(),
                             [&](const auto& s) { return m.calendar.empty() ? s.primary : s.id == m.calendar; });
            if (source == subscriptions.sources.end() || !source->role || !source->writable) {
                error = "请选择已订阅的可写日历";
                return false;
            }
            entry.preview.reference = source->role == 3;
            entry.preview.mirror = source->role == 4;
            if (std::any_of(cached.begin(), cached.end(), [&](const auto& e) { return e.transaction == job; }))
                return true;
        } else {
            if (std::any_of(outbox.begin(), outbox.end(), [&](const auto& e) { return e.change.key == m.key; })) {
                error = "这条日程已有本机修改，请先同步或撤回";
                return false;
            }
            entry.original =
                *std::find_if(cached.begin(), cached.end(), [&](const auto& e) { return e.key == m.key; });
        }
        entry.request = json;
        auto next = outbox;
        next.push_back(std::move(entry));
        if (!InstallLocked(cached, subscriptions, &next)) {
            error = "日程未能保存到设备";
            return false;
        }
    }
    last_command = json;
    last_job = job;
    written_id.clear();
    write_state = "pending";
    if (!last_sync_failed || op == "sync") retry_after = 0;
    return true;
}
bool HasQueuedChanges() {
    std::lock_guard lock(mutex);
    return !LoadCache() || !outbox.empty();
}

bool RequestCheck(uint32_t row, uint32_t version, bool done) {
    if (agenda::calendar_scope) return false;
    {
        std::lock_guard lock(mutex);
        if (!LoadCache() || version != Revision() || !row) return false;
        const auto visible = WithLocalChanges(cached,outbox);
        if (row > visible.size()) return false;
        const auto& e = visible[row - 1];
        if (e.labels.empty() || e.holiday || e.reference) return false;
        std::vector<planner::Task> tasks;
        AppendToPlanner({e}, time_zone::OffsetMinutes(), tasks);
        tasks.front().kind = planner::ItemKind::Calendar;
        if (!planner::CheckCalendarEvent(tasks.front(), done)) return false;
    }
    official::RequestSync();
    return true;
}
bool MaintainCompleted(int today) {
    if (today < 20200101) return false;
    const int cutoff = agenda::Cutoff(today, agenda::event_days);
    if (!cutoff) return true;
    std::lock_guard lock(mutex);
    if (running || !LoadCache()) return false;
    const int offset = time_zone::OffsetMinutes();
    auto expired = [&](const Event& e) { return CompletedExpired(e, cutoff, offset); };
    const auto undated = [](const Event& e) { return e.done && !e.labels.empty() && !e.completed_date; };
    if (std::none_of(cached.begin(), cached.end(), [&](const Event& e) { return expired(e) || undated(e); }))
        return true;
    Events next = cached;
    std::erase_if(next, expired);
    for (auto& e : next)
        if (undated(e)) e.completed_date = today;
    return InstallLocked(std::move(next), subscriptions);
}

void RefreshLinked() {
    std::lock_guard lock(mutex);
    if (!agenda::calendar_scope && !refresh.empty() && throttle_until <= time(nullptr)) retry_after = 0;
}

static void ObserveCalendarDrafts(int64_t now) {
    static uint32_t checked_revision = 0;
    if (!last_sync_failed && !agenda::calendar_scope && !refresh.empty() && checked_revision != planner::Revision()) {
        std::vector<planner::Task> rows;
        if (planner::ReadSyncRows(rows)) {
            checked_revision = planner::Revision();
            const bool writable = std::any_of(subscriptions.sources.begin(), subscriptions.sources.end(), WritableDestination);
            if (std::any_of(rows.begin(), rows.end(), [writable](const auto& t) {
                    return !t.cal_scope && ((writable && t.calendar == planner::CalendarLink::Create) ||
                                            (t.calendar == planner::CalendarLink::Remove && planner::CalendarPurgeReady(t)));
                }))
                retry_after = std::min<int64_t>(retry_after, now);
        }
    }
}
bool Due() {
    if (agenda::calendar_scope) return false;
    std::lock_guard lock(mutex);
    auto now = time(nullptr);
    ObserveCalendarDrafts(now);
    return !refresh.empty() && CalendarDue(now);
}
void Tick(bool online) {
    std::lock_guard lock(mutex);
    if (running) return;
    if (requested_until && esp_timer_get_time() >= requested_until) {
        requested_until = 0;
        login_active = false;
        audit_requested = false;
        message = "请检查网络和时间";
    }
    auto now = time(nullptr);
    ObserveCalendarDrafts(now);
    const bool manual = requested_until != 0;
    // A pending quick try holds the link only while it could still run: off
    // line (the session ended, the link dropped) the device may sleep, and
    // the try waits for the next connection like any other due sync.
    if (!online) retry_hold_until_us = 0;
    if (!online || now < 1577836800) return;
    if (agenda::calendar_scope ||
        (!manual && (refresh.empty() || !CalendarDue(now)))) {
        static int64_t next_allocation_attempt = 0;
        if (esp_timer_get_time() >= next_allocation_attempt && almanac::Due(LocalYear(now))) {
            running = true;
            if (xTaskCreate(AlmanacTask, "almanac", 18432, nullptr, 3, nullptr) != pdPASS) {
                running = false;
                next_allocation_attempt = esp_timer_get_time() + 60 * kSecond;
            }
        }
        return;
    }
    running = true;
    retry_hold_until_us = 0;
    requested_until = 0;
    message = refresh.empty() ? "请求登录码" : "连接微软";
    if (xTaskCreate(WorkerTask, "outlook", 10240, manual ? reinterpret_cast<void*>(1) : nullptr, 3,
                    nullptr) != pdPASS) {
        running = false;
        retry_after = backoff.Fail(now);
        login_active = false;
        message = "内存不足";
    }
}
bool Busy() { return running.load() || esp_timer_get_time() < retry_hold_until_us.load(); }
std::string Status() {
    if (agenda::calendar_scope == agenda::kNoService) return "日历同步已关闭";
    if (agenda::calendar_scope) return official::CalendarStatus();
    std::lock_guard lock(mutex);
    if (login_active) return "请在网页完成登录";
    if (!message.empty()) return message;
    if (last_sync_failed && *last_failure) return last_failure;
    if (client_id.empty()) return "请在同步设置填写应用ID";
    return refresh.empty() ? "请在网页授权" : "按键同步";
}
std::string LoginState() {
    std::lock_guard lock(mutex);
    Json root(cJSON_CreateObject(), cJSON_Delete);
    const bool code = login_active && refresh.empty() && message.starts_with("登录码 ");
    if (!root || !cJSON_AddBoolToObject(root.get(), "configured", !client_id.empty()) ||
        !cJSON_AddBoolToObject(root.get(), "linked", !refresh.empty()) ||
        !cJSON_AddBoolToObject(root.get(), "active", login_active) ||
        !cJSON_AddStringToObject(root.get(), "code", code ? message.c_str() + std::string_view("登录码 ").size() : "") ||
        !cJSON_AddStringToObject(root.get(), "url", code ? verification_uri.c_str() : "") ||
        !cJSON_AddStringToObject(root.get(), "message", code ? "等待微软确认" : message.c_str())) return {};
    std::unique_ptr<char, decltype(&cJSON_free)> result(cJSON_PrintUnformatted(root.get()), cJSON_free);
    return result ? result.get() : "";
}
uint32_t Revision() { return revision.load() + agenda::settings_revision.load(); }
bool AppendCached(std::vector<planner::Task>& tasks, uint32_t& rev, int offset) {
    if (agenda::calendar_scope) {
        rev = Revision();
        return true;
    }
    std::lock_guard lock(mutex);
    if (!LoadCache()) return false;
    std::vector<planner::Task> projected;
    Events overlay;
    if (!outbox.empty()) overlay = WithLocalChanges(cached, outbox);
    const auto& visible = outbox.empty() ? cached : overlay;
    AppendToPlanner(visible, offset, projected);
    const auto installation = Board::GetInstance().GetUuid();
    for (auto& e : projected) {
        if (planner::HiddenCalendar(e.event_key)) continue;
        const auto& transaction = visible[e.id - 1].transaction;
        const auto existing = std::find_if(tasks.begin(), tasks.end(), [&](const auto& row) {
            if (!row.event_key.empty()) return row.event_key == e.event_key;
            return row.calendar != planner::CalendarLink::None && transaction.size() == 32 &&
                   transaction == official::JobId(installation, row.id);
        });
        if (existing == tasks.end())
            tasks.push_back(std::move(e));
        else if (e.kind == planner::ItemKind::Holiday)
            *existing = std::move(e);
        else if (std::any_of(outbox.begin(), outbox.end(), [&](const auto& q) {
                     return q.change.op == "update" && q.change.key == e.event_key;
                 })) {
            existing->title = e.title;
            existing->date = e.date;
            existing->minutes = e.minutes;
            existing->end_date = e.end_date;
            existing->end_minutes = e.end_minutes;
        }
    }
    std::erase_if(tasks, [&](const auto& t) {
        return std::any_of(outbox.begin(), outbox.end(), [&](const auto& q) {
            return q.change.op == "delete" && q.issue.empty() && t.event_key == q.change.key;
        });
    });
    std::stable_sort(tasks.begin(), tasks.end(), [](const auto& a, const auto& b) {
        return std::tie(a.date, a.minutes, a.id) < std::tie(b.date, b.minutes, b.id);
    });
    rev = Revision();
    return true;
}
}  // namespace outlook
