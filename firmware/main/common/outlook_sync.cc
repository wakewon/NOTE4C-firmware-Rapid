#include "outlook_sync.h"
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
std::string verification_site = "www.microsoft.com/link";
Events cached;
Subscriptions subscriptions;
std::atomic<bool> needs_station{false};
std::string last_command, last_job, write_state, written_id;
Mutation pending_write;
int active_slot = -1;
bool loaded = false;
std::atomic<bool> running{false};
std::atomic<uint32_t> revision{0};
int64_t requested_until = 0;
// Civil epoch survives deep sleep. Cap the comparison if SNTP corrects the RTC.
RTC_DATA_ATTR int64_t retry_after = 0;

struct Nvs {
    nvs_handle_t h = 0;
    explicit Nvs(nvs_open_mode_t mode) { nvs_open("outlook", mode, &h); }
    ~Nvs() {
        if (h) nvs_close(h);
    }
};

bool LoadCache() {
    if (loaded || active_slot < 0) return true;
    if (!esp_spiffs_mounted("assets")) return false;
    std::unique_ptr<FILE, decltype(&fclose)> file(fopen(kFiles[active_slot], "rb"), fclose);
    if (!file || fseek(file.get(), 0, SEEK_END)) return false;
    long size = ftell(file.get());
    if (size < 2 || size > 512 * 1024 || fseek(file.get(), 0, SEEK_SET)) return false;
    std::string data(size, '\0');
    if (fread(data.data(), 1, size, file.get()) != size_t(size)) return false;
    const auto split = data.find('\n');
    Subscriptions saved;
    if (split != data.npos && !DecodeSubscriptions(data.substr(0, split), saved)) return false;
    loaded = Decode(split == data.npos ? data : data.substr(split + 1), cached);
    if (loaded) {
        for (auto &source : saved.sources)
            if (source.role == 2) source.role = 1;
        for (auto &event : cached) {
            event.labels.clear();
            event.done = false;
            event.completed_date = 0;
        }
        subscriptions = std::move(saved);
    }
    return loaded;
}

bool InstallLocked(Events next, Subscriptions prefs) {
    if (LoadCache() && active_slot >= 0 && next == cached && subscriptions == prefs) return true;
    auto data = Encode(next);
    if (data.empty() || !esp_spiffs_mounted("assets")) return false;
    const auto meta = EncodeSubscriptions(prefs);
    if (meta.empty()) return false;
    data = meta + "\n" + data;
    int slot = active_slot == 0 ? 1 : 0;
    FILE* f = fopen(kFiles[slot], "wb");
    if (!f) return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size() && !fflush(f) && !fsync(fileno(f));
    if (fclose(f) || !ok) return false;
    // NVS publishes the slot only after the entire inactive file is durable.
    Nvs store(NVS_READWRITE);
    if (!store.h || nvs_set_u8(store.h, "slot", slot) || nvs_commit(store.h)) return false;
    active_slot = slot;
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
        verification_site = uri.substr(8);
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
    Response Read(const std::string& url, const std::string& zone) {
        if (!client_ || !url.starts_with("https://graph.microsoft.com/v1.0/") ||
            esp_http_client_set_url(client_, url.c_str()) ||
            esp_http_client_set_header(client_, "Prefer", ("outlook.timezone=\"" + zone + "\"").c_str()))
            return {};
        for (int i = 0; i < 2; ++i) {
            data_.clear();
            overflow_ = false;
            if (esp_http_client_perform(client_) == ESP_OK && !overflow_ &&
                esp_http_client_is_complete_data_received(client_)) {
                const auto status = esp_http_client_get_status_code(client_);
                if (i || (status != 502 && status != 503 && status != 504)) return {status, std::move(data_)};
            }
            esp_http_client_close(client_);
            if (overflow_) break;
            if (!i) vTaskDelay(pdMS_TO_TICKS(1000));
        }
        return {};
    }

   private:
    static esp_err_t OnEvent(esp_http_client_event_t* event) {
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
};

void Worker(void* arg) {
    // Mutations of the client ID and removal are excluded while running.
    bool manual = arg != nullptr;
    std::string access, error;
    if (!refresh.empty() && esp_timer_get_time() < access_until) {
        access = session_access;
    } else if (!refresh.empty()) {
        Token(RequestWithRetry(std::string(kAuth) + "token", "client_id=" + client_id +
                                                                 "&grant_type=refresh_token&scope=" + kScope +
                                                                 "&refresh_token=" + FormValue(refresh)),
              access, error);
        if (error == "invalid_grant" || error == "interaction_required") {
            error = "请在同步设置解绑再登录";
        }
    } else if (manual)
        Login(access, error);
    Mutation edit;
    Subscriptions prefs;
    {
        std::lock_guard lock(mutex);
        if (!LoadCache()) error = "日历缓存无法读取";
        prefs = subscriptions;
        edit = std::move(pending_write);
        pending_write = {};
    }
    const bool fetch_only = edit.op == "sync" || edit.op == "subscriptions";
    if (edit.op == "subscriptions" && !SelectSubscriptions(edit.payload, prefs))
        error = "订阅目录已变化，请刷新";
    bool wrote = false;
    if (!edit.op.empty() && !fetch_only && error.empty() && !access.empty()) {
        const auto method = edit.op == "create"                           ? HTTP_METHOD_POST
                            : edit.op == "update" ? HTTP_METHOD_PATCH
                                                                          : HTTP_METHOD_DELETE;
        const auto r =
            Http(EventUrl(edit.key, edit.calendar), edit.payload, access, "UTC", method, edit.etag);
        wrote = r.status == (edit.op == "create" ? 201 : edit.op == "delete" ? 204 : 200);
        if (wrote && edit.op == "delete" && !planner::CalendarDeleted(edit.key)) error = "清单删除待核对";
        if (wrote && edit.op == "create") {
            Json saved(cJSON_Parse(r.body.c_str()), cJSON_Delete);
            std::lock_guard lock(mutex);
            written_id = Field(saved.get(), "id");
        }
        if (r.status == 401) access_until = 0;
        if (!wrote) {
            if (!r.status)
                error = "结果待确认，请刷新核对";
            else if (r.status == 412 || r.status == 404)
                error = "云端日程已更改，请刷新";
            else
                error = "写入失败 HTTP " + std::to_string(r.status);
        }
    }
    bool needs_directory = false, missing_destination = false;
    std::vector<planner::Task> drafts;
    size_t delivered = 0;
    if (error.empty() && !access.empty() && (edit.op.empty() || edit.op == "sync") &&
        planner::ReadSyncRows(drafts)) {
        for (auto task : drafts) {
            using planner::CalendarLink;
            if (task.cal_scope) continue;
            if (task.calendar == CalendarLink::Remove) {
                if (!agenda::PurgeAllowed(task, planner::Today())) {
                    planner::CancelPurge(task);
                    continue;
                }
                if (!planner::CalendarPurgeReady(task)) continue;
                auto r = Http(EventUrl(task.event_key) + "?$select=id,attendees,isOrganizer,type,changeKey",
                              {}, access, "UTC");
                bool removed = r.status == 404;
                if (r.status == 200) {
                    Json j(cJSON_Parse(r.body.c_str()), cJSON_Delete);
                    auto attendees = cJSON_GetObjectItemCaseSensitive(j.get(), "attendees");
                    auto etag = Field(j.get(), "@odata.etag");
                    auto cached_row = std::find_if(cached.begin(), cached.end(),
                                                   [&](const auto& e) { return e.key == task.event_key; });
                    const std::string expected =
                        cached_row == cached.end() ? task.event_version : cached_row->etag;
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
                continue;
            }
            if (task.calendar != CalendarLink::Create && task.calendar != CalendarLink::Sending)
                continue;
            auto dest = std::find_if(prefs.sources.begin(), prefs.sources.end(),
                                     [](const Source &s) { return s.primary && (s.role == 1 || s.role == 4) && s.writable; });
            if (dest == prefs.sources.end()) {
                needs_directory = prefs.sources.empty();
                missing_destination = !needs_directory;
                break;
            } // Fetch the calendar directory before routing a draft.
            const auto job = official::JobId(Board::GetInstance().GetUuid(), task.id);
            const bool all = task.minutes < 0;
            const int end = all && !task.end_date ? planner::AddDays(task.date, 1) : task.end_date;
            const int offset = time_zone::OffsetMinutes();
            const auto request =
                "{\"op\":\"create\",\"job\":\"" + job + "\",\"type\":" + std::to_string(int(all)) +
                ",\"start\":" + std::to_string(task.date) + ",\"m\":" + std::to_string(all ? 0 : task.minutes) +
                ",\"end\":" + std::to_string(end) + ",\"n\":" + std::to_string(all ? 0 : task.end_minutes) +
                ",\"offset\":" + std::to_string(offset) +
                ",\"title\":" + voice::contract::JsonString(task.title) + "}";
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
                error = "Outlook 日程待重试";
                break;
            }
            Json response(cJSON_Parse(r.body.c_str()),cJSON_Delete);
            const auto key = Field(response.get(),"id");
            if (key.empty() || !planner::UpdateCalendarLink(task,CalendarLink::Linked,key)) {
                error = "日历回执待重试";
                break;
            }
            if (++delivered == 4) break;
        }
    }
    if (error.empty() && !access.empty()) {
        SetStatus("同步中");
        const auto now = time(nullptr);
        struct tm t{};
        localtime_r(&now, &t);
        Events events;
        GraphReader reader(access);
        const int64_t deadline = esp_timer_get_time() + 100 * kSecond;
        auto get = [&](const std::string& url, const std::string& zone) -> std::string {
            if (esp_timer_get_time() >= deadline) {
                error = "同步超时";
                return {};
            }
            auto r = reader.Read(url, zone);
            if (r.status == 200) return std::move(r.body);
            if (r.status == 401) access_until = 0;
            error = r.status ? "日历服务 " + std::to_string(r.status) : "日历网络失败";
            return {};
        };
        // All writers to cached are excluded while this worker is running.
        if (Fetch(get, (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday, events, error,
                  &prefs, time_zone::OffsetMinutes(), cached)) {
            std::lock_guard lock(mutex);
            if (!InstallLocked(std::move(events), std::move(prefs))) error = "日历缓存保存失败";
            else {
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
                    // A newly created event in the device Outlook editor also gets an official checkbox.
                    if (e.mirror || (wrote && edit.op == "create" && e.key == written_id))
                        t.delivery = planner::Delivery::Create;
                    linked.push_back(std::move(t));
                }
                if (!planner::ReconcileCalendar(linked, planner::AddDays(planner::Today(), -8)))
                    error = "日历清单缓存待重试";
            }
        }
    }
    {
        std::lock_guard lock(mutex);
        retry_after =
            time(nullptr) + (error.empty() ? ((delivered == 4 || needs_directory) ? 2 : 3600) : 90);
        message = error.empty() ? "已同步 " + std::to_string(cached.size()) + " 项" : error;
        if (missing_destination && error.empty()) message = "请订阅可写的默认日历以发送草稿";
        if (!edit.op.empty()) {
            write_state = (wrote || (fetch_only && error.empty())) ? "saved" : "failed";
            if (wrote && !error.empty()) message = "云端已保存，缓存待刷新";
        }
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
        if (!agenda::calendar_scope)
            Worker(arg);
        else {
            std::lock_guard lock(mutex);
            running = false;
            pending_write = {};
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
    if (id.size() != 36) return false;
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
    std::lock_guard lock(mutex);
    std::vector<planner::Task> rows;
    if (running || !planner::ReadSyncRows(rows) || std::any_of(rows.begin(), rows.end(), [](const auto &t) {
            return t.calendar == planner::CalendarLink::Sending;
        }))
        return false;
    if (!planner::ReconcileCalendar({})) return false;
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
    requested_until = 0;
    client_id.clear();
    pending_write = {};
    needs_station = false;
    message.clear();
    ++revision;
    bool ok = true;
    for (const char* path : kFiles)
        if (remove(path) && errno != ENOENT) ok = false;
    return ok;
}
bool Request() {
    if (agenda::calendar_scope) {
        official::RequestSync();
        return true;
    }
    std::lock_guard lock(mutex);
    if (running || requested_until || client_id.empty()) return false;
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
                } else if (line == "todo status") {
                    printf("Official status: %s\n", official::Status().c_str());
                } else if (line.starts_with("calendar client ")) {
                    printf("Outlook: %s\n", SetClient(line.substr(16)) ? "client saved" : "client rejected");
                } else if (line == "calendar sync") {
                    request = UsbAction::Sync;
                } else if (line == "calendar web") {
                    request = UsbAction::Web;
                } else if (line == "calendar status") {
                    printf("Outlook: %s\n", Status().c_str());
                    if (Status().starts_with("登录码"))
                        printf("Microsoft verification: https://%s\n", VerificationSite().c_str());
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
    if (with_events && !LoadCache()) return {};
    Json root(cJSON_CreateObject(), cJSON_Delete);
    if (!root || !cJSON_AddStringToObject(root.get(), "job", last_job.c_str()) ||
        !cJSON_AddStringToObject(root.get(), "result", write_state.c_str()) ||
        !cJSON_AddStringToObject(root.get(), "id", written_id.c_str()) ||
        !cJSON_AddStringToObject(root.get(), "message",
                                 message.starts_with("登录码") ? "等待微软登录" : message.c_str()) ||
        !cJSON_AddNumberToObject(root.get(), "offset", time_zone::OffsetMinutes()) ||
        !cJSON_AddBoolToObject(root.get(), "linked", !refresh.empty()))
        return {};
    if (with_events) {
        const auto year = LocalYear(time(nullptr));
        if (!cJSON_AddNumberToObject(root.get(), "fold_cutoff", planner::AddDays(planner::Today(), -3))) return {};
        cJSON_AddNumberToObject(root.get(), "publicYear", year);
        cJSON_AddBoolToObject(root.get(), "publicBundled", almanac::HasBundledYear(year));
        cJSON_AddNumberToObject(root.get(), "publicCoverage", almanac::Coverage(year));
        const auto meta = EncodeSubscriptions(subscriptions);
        if (meta.empty() || !cJSON_AddRawToObject(root.get(), "subscriptions", meta.c_str())) return {};
        std::vector<planner::Task> rows;
        uint32_t version = 0;
        if (!planner::ReadTasks(rows,&version) || !cJSON_AddNumberToObject(root.get(),"planner_revision",version))
            return {};
        Events visible = agenda::calendar_scope ? Events{} : cached;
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
    if (key.empty() || !LoadCache() || planner::Revision() != expected_revision) return false;
    auto it = std::find_if(cached.begin(), cached.end(), [&](const auto& e) { return e.key == key; });
    if (it == cached.end() || it->reference || it->holiday) return false;
    std::vector<planner::Task> event;
    AppendToPlanner({*it}, time_zone::OffsetMinutes(), event);
    return planner::CheckCalendarEvent(event.front(), done, expected_revision);
}

bool Submit(const std::string& json, std::string& error) {
    if (agenda::calendar_scope) {
        error = "当前日历使用 CalDAV";
        return false;
    }
    std::lock_guard lock(mutex);
    if (json == last_command && (write_state == "saved" || write_state == "pending")) return true;
    if (running || requested_until || official::Busy()) {
        error = "设备正在同步，请稍后重试";
        return false;
    }
    if (refresh.empty()) {
        error = "请先在设备上授权日历读写";
        return false;
    }
    if (!LoadCache()) {
        error = "日历缓存读取失败";
        return false;
    }
    Mutation m;
    if (!PrepareMutation(json, cached, time_zone::OffsetMinutes(), m, error)) return false;
    if (m.op == "subscriptions") {
        auto prefs = subscriptions;
        if (!SelectSubscriptions(json, prefs) || std::any_of(prefs.sources.begin(), prefs.sources.end(),
                                                             [](const Source &s) { return s.role == 2; })) {
            error = "订阅已更改或选项无效";
            return false;
        }
        m.payload = json;
    }
    if (m.op == "create" && !subscriptions.sources.empty()) {
        auto s = std::find_if(subscriptions.sources.begin(), subscriptions.sources.end(), [&](const auto& v) {
            return m.calendar.empty() ? v.primary : v.id == m.calendar;
        });
        if (s == subscriptions.sources.end() || !s->role || !s->writable) {
            error = "请选择已订阅的可写日历";
            return false;
        }
    }
    if (m.job == last_job && json != last_command) {
        error = "请求号已使用";
        return false;
    }
    last_command = json;
    last_job = m.job;
    pending_write = std::move(m);
    written_id.clear();
    write_state = "pending";
    running = true;
    message = "写入日历中";
    if (xTaskCreate(WorkerTask, "outlook", 10240, nullptr, 3, nullptr) != pdPASS) {
        pending_write = {};
        running = false;
        write_state = "failed";
        message = error = "内存不足";
        return false;
    }
    return true;
}
bool TakeStationRequest() { return needs_station.exchange(false); }
bool RequestCheck(uint32_t row, uint32_t version, bool done) {
    if (agenda::calendar_scope) return false;
    {
        std::lock_guard lock(mutex);
        if (!LoadCache() || version != Revision() || !row || row > cached.size()) return false;
        const auto& e = cached[row - 1];
        if (e.labels.empty() || e.holiday || e.reference) return false;
        std::vector<planner::Task> tasks;
        AppendToPlanner({e}, time_zone::OffsetMinutes(), tasks);
        tasks.front().kind = planner::ItemKind::Calendar;
        if (!planner::CheckCalendarEvent(tasks.front(), done)) return false;
    }
    official::RequestSync();
    needs_station = true;
    return true;
}
bool MaintainCompleted(int today) {
    if (today < 20200101) return false;
    const int cutoff = agenda::Cutoff(today, agenda::event_days);
    if (!cutoff) return true;
    std::lock_guard lock(mutex);
    if (running || !pending_write.op.empty() || !LoadCache()) return false;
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
    if (!agenda::calendar_scope && !refresh.empty()) retry_after = 0;
}

bool Due() {
    if (agenda::calendar_scope) return false;
    std::lock_guard lock(mutex);
    auto now = time(nullptr);
    return !refresh.empty() && (now >= retry_after || retry_after - now > 3600);
}
void Tick(bool online) {
    std::lock_guard lock(mutex);
    if (running) return;
    if (requested_until && esp_timer_get_time() >= requested_until) {
        requested_until = 0;
        message = "请检查网络和时间";
        if (!pending_write.op.empty()) {
            pending_write = {};
            write_state = "failed";
            ++revision;
        }
    }
    auto now = time(nullptr);
    static uint32_t checked_revision = 0;
    if (!agenda::calendar_scope && !refresh.empty() && checked_revision != planner::Revision()) {
        std::vector<planner::Task> rows;
        if (planner::ReadSyncRows(rows)) {
            checked_revision = planner::Revision();
            if (std::any_of(rows.begin(), rows.end(), [](const auto& t) {
                    return !t.cal_scope && (t.calendar == planner::CalendarLink::Create ||
                                            t.calendar == planner::CalendarLink::Remove);
                }))
                retry_after = std::min<int64_t>(retry_after, time(nullptr) + 1);
        }
    }
    const bool manual = requested_until != 0;
    if (!online || now < 1577836800) return;
    if (agenda::calendar_scope ||
        (!manual && (refresh.empty() || (retry_after > now && retry_after - now <= 3600)))) {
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
    requested_until = 0;
    message = refresh.empty() ? "请求登录码" : "连接微软";
    if (xTaskCreate(WorkerTask, "outlook", 10240, manual ? reinterpret_cast<void*>(1) : nullptr, 3,
                    nullptr) != pdPASS) {
        running = false;
        retry_after = now + 900;
        message = "内存不足";
        if (!pending_write.op.empty()) {
            pending_write = {};
            write_state = "failed";
            ++revision;
        }
    }
}
bool Busy() { return running.load(); }
std::string Status() {
    if (agenda::calendar_scope) return "CalDAV · 网页管理";
    std::lock_guard lock(mutex);
    if (!message.empty()) return message;
    if (client_id.empty()) return "请在同步设置填写应用ID";
    return refresh.empty() ? "按键登录" : "按键同步";
}
std::string VerificationSite() {
    if (agenda::calendar_scope) return "在网页配置";
    std::lock_guard lock(mutex);
    return verification_site;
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
    AppendToPlanner(cached, offset, projected);
    const auto installation = Board::GetInstance().GetUuid();
    for (auto& e : projected) {
        if (planner::HiddenCalendar(e.event_key)) continue;
        const auto& transaction = cached[e.id - 1].transaction;
        const auto existing = std::find_if(tasks.begin(), tasks.end(), [&](const auto& row) {
            if (!row.event_key.empty()) return row.event_key == e.event_key;
            return row.calendar != planner::CalendarLink::None && transaction.size() == 32 &&
                   transaction == official::JobId(installation, row.id);
        });
        if (existing == tasks.end())
            tasks.push_back(std::move(e));
        else if (e.kind == planner::ItemKind::Holiday)
            *existing = std::move(e);
    }
    std::stable_sort(tasks.begin(), tasks.end(), [](const auto& a, const auto& b) {
        return std::tie(a.date, a.minutes, a.id) < std::tie(b.date, b.minutes, b.id);
    });
    rev = Revision();
    return true;
}
}  // namespace outlook
