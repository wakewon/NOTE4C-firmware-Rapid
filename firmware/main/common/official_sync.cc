#include "http_budget.h"
#include "official_todos.h"
#include "agenda_settings.h"
#include "sync_policy.h"
#include "board.h"
#include <esp_attr.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <ctime>
#include <mutex>
#include <memory>

namespace official {
namespace {
std::mutex mutex;
std::string key, device, legacy_device, status = "请在网页管理绑定待办";
std::atomic<bool> running{false};
std::atomic<uint32_t> revision{0};
RTC_DATA_ATTR int64_t next_sync = 0;
RTC_DATA_ATTR int64_t next_calendar = 0;
RTC_DATA_ATTR agenda::SyncBackoff task_backoff{}, calendar_backoff{};
RTC_DATA_ATTR uint32_t observed = 0;
std::string calendar_status;
std::string task_summary;
std::string CompactResult(const std::string& result, bool ok) {
    if (result.find("核对") != result.npos || result.find("冲突") != result.npos) return "请在网页核对";
    if (result.find("权限") != result.npos || result.find("令牌") != result.npos ||
        result.find("授权") != result.npos || result.find("密钥") != result.npos) return "检查账号授权";
    if (result.find("上限") != result.npos || result.find("已满") != result.npos) return "清单已满";
    if (!ok) return "失败 · 见网页";
    if (result.find("继续同步") != result.npos) return "继续同步";
    return "已同步";
}
bool Enabled(bool calendar) {
    const auto r = agenda::reminder_scope.load(), c = agenda::calendar_scope.load();
    return calendar ? (c && c != agenda::kNoService) :
        (r != agenda::kNoService && (!agenda::OfficialScope(r) || !key.empty()));
}
bool DueSide(bool calendar, int64_t now) {
    return Enabled(calendar) && (calendar ? calendar_backoff : task_backoff).Due(now, calendar ? next_calendar : next_sync,
        calendar ? agenda::calendar_interval.load() : agenda::reminder_interval.load());
}
void ScheduleEdits(int64_t now) {
    const auto rev = planner::Revision();
    if (observed == rev) return;
    std::vector<planner::Task> rows;
    if (!planner::ReadSyncRows(rows)) return;
    observed = rev;
    for (const auto& t : rows) {
        if (!task_backoff.failures && t.task_scope == agenda::reminder_scope && !agenda::DeferredMigration(t) &&
            (t.delivery == planner::Delivery::Create || t.delivery == planner::Delivery::Edit ||
             t.delivery == planner::Delivery::Remove))
            next_sync = std::min<int64_t>(next_sync, now);
        if (!calendar_backoff.failures && t.cal_scope == agenda::calendar_scope && (t.calendar == planner::CalendarLink::Create ||
            t.calendar == planner::CalendarLink::Remove || t.calendar == planner::CalendarLink::Edit))
            next_calendar = std::min<int64_t>(next_calendar, now);
    }
}
Response Send(const char *method, const std::string &path, const std::string &body) {
    const auto url = "https://cloud.zectrix.com/open/v1" + path;
    bounded_http::Budget budget(25000, 10000);
    esp_http_client_config_t cfg{};
    cfg.url = url.c_str();
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.disable_auto_redirect = true;
    cfg.max_authorization_retries = -1;
    cfg.timeout_ms = 10000;
    cfg.method = std::string_view(method) == "GET"    ? HTTP_METHOD_GET
                 : std::string_view(method) == "POST" ? HTTP_METHOD_POST
                 : std::string_view(method) == "PUT"  ? HTTP_METHOD_PUT
                                                      : HTTP_METHOD_DELETE;
    auto *c = esp_http_client_init(&cfg);
    if (!c) return {};
    std::unique_ptr<esp_http_client, decltype(&esp_http_client_cleanup)> guard(c, esp_http_client_cleanup);
    if (esp_http_client_set_header(c, "X-API-Key", key.c_str()) ||
        esp_http_client_set_header(c, "Content-Type", "application/json") ||
        !budget.Next(c) || esp_http_client_open(c, body.size()))
        return {};
    for (size_t pos = 0; pos < body.size();) {
        if (!budget.Next(c)) return {};
        int written = esp_http_client_write(c, body.data() + pos, body.size() - pos);
        if (written <= 0) return {};
        pos += written;
    }
    constexpr int limit = 128 * 1024;
    if (!budget.Next(c)) return {};
    const auto length = esp_http_client_fetch_headers(c);
    if (length < 0 || length > limit) return {};
    Response r{esp_http_client_get_status_code(c), {}};
    char buf[1024];
    while (budget.Next(c)) {
        int n = esp_http_client_read(c, buf, sizeof(buf));
        if (n < 0 || r.body.size() + n > limit) return {};
        if (!n) return esp_http_client_is_complete_data_received(c) ? r : Response{};
        r.body.append(buf, n);
    }
    return {};
}
void Worker(void* arg) {
    {
        const bool calendar = arg != nullptr;
        const auto initial = planner::Revision();
        std::string result;
        bool ok = false;
        try {
            std::shared_lock session(agenda::ServiceLock());
            auto install = Board::GetInstance().GetUuid();
            if (!calendar && agenda::OfficialScope(agenda::reminder_scope) && !key.empty())
                ok = Synchronize(device, install, planner::Today(), Send, result);
            else
                ok = agenda::RunSelected(install, planner::Today(), result, calendar);
        } catch (const std::bad_alloc &) { result = "同步内存不足"; }
        const auto now = time(nullptr);
        std::lock_guard lock(mutex);
        (calendar ? calendar_status : status) = result;
        if (!calendar) task_summary = CompactResult(result, ok);
        auto& deadline = calendar ? next_calendar : next_sync;
        const int minutes = calendar ? agenda::calendar_interval.load() : agenda::reminder_interval.load();
        auto& backoff = calendar ? calendar_backoff : task_backoff;
        if (ok) backoff = {};
        const int64_t next = ok ? now + minutes * 60 : backoff.Fail(now);
        if (deadline != 0) deadline = next;
        if (result == "官方待办继续同步") deadline = now + 2;
        if (initial != planner::Revision()) {
            ++revision;
            if (ok) ScheduleEdits(now);
            else observed = planner::Revision(); // Partial imports must not cancel the retry delay.
        }
        running = false;
    }
    vTaskDelete(nullptr);
}
} // namespace
void Init() {
    std::lock_guard lock(mutex);
    nvs_handle_t h;
    if (nvs_open("official_todo", NVS_READONLY, &h) != ESP_OK) return;
    char buffer[544]{};
    size_t n = sizeof(buffer);
    if (!nvs_get_str(h, "binding", buffer, &n)) {
        std::string binding = buffer;
        auto sep = binding.find('\n');
        if (sep != binding.npos) {
            device = binding.substr(0, sep);
            key = binding.substr(sep + 1);
        }
    }
    char first_id[18]{};
    n = sizeof(first_id);
    legacy_device = nvs_get_str(h, "list_base", first_id, &n) == ESP_OK ? first_id : device;
    agenda::SelectOfficialList(device, legacy_device);
    nvs_close(h);
    if (!key.empty()) status = "官方待办已绑定";
}
bool ClearConnection() {
    std::lock_guard lock(mutex);
    nvs_handle_t h;
    auto rc = nvs_open("official_todo", NVS_READWRITE, &h);
    if (rc != ESP_OK) return false;
    bool ok = !nvs_erase_all(h) && !nvs_commit(h);
    nvs_close(h);
    if (!ok) return false;
    device.clear();
    key.clear();
    legacy_device.clear();
    status = "请在网页管理绑定待办";
    task_summary.clear();
    next_sync = 0;

    ++revision;
    return true;
}
bool Configure(std::string value, std::string id) {
    std::unique_lock session(agenda::ServiceLock(), std::try_to_lock);
    if (!session || !agenda::OfficialScope(agenda::reminder_scope)) return false;
    if (value.empty()) return agenda::DisconnectNative(false);
    if (running || value.size() > 512 ||
        std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 33 || c > 126; }))
        return false;
    {
        if (id.size() != 17 || value.size() < 8) return false;
        for (size_t i = 0; i < id.size(); ++i) {
            if (i % 3 == 2 ? id[i] != ':' : !std::isxdigit(static_cast<unsigned char>(id[i]))) return false;
            id[i] = std::toupper(static_cast<unsigned char>(id[i]));
        }
    }
    bool changed;
    {
        std::lock_guard lock(mutex);
        changed = !device.empty() && id != device;
    }
    if (changed && !agenda::DisconnectNative(false)) return false;
    std::lock_guard lock(mutex);
    nvs_handle_t h;
    if (nvs_open("official_todo", NVS_READWRITE, &h) != ESP_OK) return false;
    const auto first = legacy_device.empty() ? id : legacy_device;
    bool ok = !nvs_set_str(h, "list_base", first.c_str()) &&
              !nvs_set_str(h, "binding", (id + "\n" + value).c_str()) && !nvs_commit(h);
    nvs_close(h);
    if (ok) {
        key = std::move(value);
        device = std::move(id);
        legacy_device = first;
        agenda::SelectOfficialList(device, legacy_device);

        next_sync = 0;
        task_backoff = {};
        task_summary.clear();
        status = key.empty() ? "官方待办已停用" : "官方待办等待联网";
    }
    return ok;
}
bool Due() {
    std::lock_guard lock(mutex);
    const auto now = time(nullptr);
    ScheduleEdits(now);
    return DueSide(false, now) || DueSide(true, now);
}
uint32_t Revision() { return revision.load(); }
bool Busy() { return running.load(); }
void RequestSync(bool calendar) {
    std::lock_guard lock(mutex);
    (calendar ? next_calendar : next_sync) = 0;
    (calendar ? calendar_backoff : task_backoff) = {};
}
void Tick(bool online) {
    agenda::RetryPendingSettings();
    if (!online) return;
    std::lock_guard lock(mutex);
    if (running || !planner::Today()) return;
    auto now = time(nullptr);
    ScheduleEdits(now);
    const bool calendar = !DueSide(false, now);
    if (calendar && !DueSide(true, now)) return;
    auto& deadline = calendar ? next_calendar : next_sync;
    deadline = now + 60;
    running = true;
    auto& message = calendar ? calendar_status : status;
    if (!calendar) task_summary = "同步中";
    message = calendar ? "日历同步中" : "待办同步中";
    if (xTaskCreate(Worker, "official_todos", 16384, calendar ? reinterpret_cast<void*>(1) : nullptr, 3, nullptr) != pdPASS) {
        running = false;
        deadline = (calendar ? calendar_backoff : task_backoff).Fail(now);
        message = "同步内存不足";
        if (!calendar) task_summary = "内存不足";
    }
}
std::string CalendarStatus() {
    std::lock_guard lock(mutex);
    return calendar_status.empty() ? "CalDAV 日历待同步" : calendar_status;
}
std::string Status(bool compact) {
    std::lock_guard lock(mutex);
    if (agenda::reminder_scope == agenda::kNoService) return compact ? "已关闭" : "待办同步已关闭";
    if (compact) {
        if (!task_summary.empty()) return task_summary;
        return Enabled(false) ? "等待联网" : "网页绑定账号";
    }
    if (!agenda::OfficialScope(agenda::reminder_scope) && status == "请在网页管理绑定待办")
        return "待办服务就绪，等待联网检查";
    return status;
}
} // namespace official
