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
uint32_t observed = 0;
bool requested = false;
Response Send(const char *method, const std::string &path, const std::string &body) {
    const auto url = "https://cloud.zectrix.com/open/v1" + path;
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
        esp_http_client_open(c, body.size()))
        return {};
    for (size_t pos = 0; pos < body.size();) {
        int written = esp_http_client_write(c, body.data() + pos, body.size() - pos);
        if (written <= 0) return {};
        pos += written;
    }
    constexpr int limit = 128 * 1024;
    const auto length = esp_http_client_fetch_headers(c);
    if (length < 0 || length > limit) return {};
    Response r{esp_http_client_get_status_code(c), {}};
    char buf[1024];
    const auto deadline = esp_timer_get_time() + 15000000;
    while (esp_timer_get_time() < deadline) {
        int n = esp_http_client_read(c, buf, sizeof(buf));
        if (n < 0 || r.body.size() + n > limit) return {};
        if (!n) return esp_http_client_is_complete_data_received(c) ? r : Response{};
        r.body.append(buf, n);
    }
    return {};
}
void Worker(void *) {
    // Configure cannot replace credentials while running is set.
    {
        const auto initial = planner::Revision();
        std::string result;
        bool ok = false;
        try {
            std::shared_lock session(agenda::ServiceLock());
            auto install = Board::GetInstance().GetUuid();
            ok = !agenda::OfficialScope(agenda::reminder_scope) || key.empty() ||
                 Synchronize(device, install, planner::Today(), Send, result);
            if (!agenda::OfficialScope(agenda::reminder_scope) || agenda::calendar_scope) {
                const bool other = agenda::RunSelected(install, planner::Today(), result);
                ok = ok && other;
            }
        } catch (const std::bad_alloc &) {
            result = "官方待办同步内存不足";
        }
        std::lock_guard lock(mutex);
        status = result;
        next_sync = time(nullptr) + (result == "官方待办继续同步" ? 2 : ok ? 900 : 60);
        if (ok) {
            std::vector<planner::Task> rows;
            if (planner::ReadSyncRows(rows) &&
                std::any_of(rows.begin(), rows.end(),
                            [](const auto& t) {
                                return t.task_scope == agenda::reminder_scope &&
                                       (t.delivery == planner::Delivery::Create ||
                                        t.delivery == planner::Delivery::Edit ||
                                        t.delivery == planner::Delivery::Remove);
                            }) &&
                result == "官方待办已同步")
                next_sync = time(nullptr) + 2;
        }
        if (initial != planner::Revision() &&
            (agenda::calendar_scope || !agenda::OfficialScope(agenda::reminder_scope)) && ok)
            next_sync = std::min<int64_t>(next_sync, time(nullptr) + 2);
        observed = planner::Revision();
        if (initial != observed) ++revision;
        running = false;
    }
    vTaskDelete(nullptr);
}
} // namespace
void Init() {
    agenda::InitSettings();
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
bool Configure(std::string value, std::string id) {
    std::lock_guard lock(mutex);
    std::unique_lock session(agenda::ServiceLock(), std::try_to_lock);
    if (!session || running || value.size() > 512 ||
        std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 33 || c > 126; }))
        return false;
    if (value.empty())
        id = device;
    else {
        if (id.size() != 17 || value.size() < 8) return false;
        for (size_t i = 0; i < id.size(); ++i) {
            if (i % 3 == 2 ? id[i] != ':' : !std::isxdigit(static_cast<unsigned char>(id[i]))) return false;
            id[i] = std::toupper(static_cast<unsigned char>(id[i]));
        }
    }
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
        requested = !key.empty();
        next_sync = 0;
        status = key.empty() ? "官方待办已停用" : "官方待办等待联网";
    }
    return ok;
}
bool Due() {
    std::lock_guard lock(mutex);
    return (!key.empty() || !agenda::OfficialScope(agenda::reminder_scope) || agenda::calendar_scope) &&
           (requested || time(nullptr) >= next_sync || next_sync - time(nullptr) > 900);
}
uint32_t Revision() { return revision.load(); }
bool Busy() { return running.load(); }
void RequestSync() {
    std::lock_guard lock(mutex);
    requested = true;
}
void Tick(bool online) {
    if (!online) return;
    std::lock_guard lock(mutex);
    if ((key.empty() && !agenda::calendar_scope && agenda::OfficialScope(agenda::reminder_scope)) ||
        running || !planner::Today())
        return;
    auto now = time(nullptr);
    if (observed != planner::Revision()) {
        observed = planner::Revision();
        next_sync = std::min<int64_t>(next_sync, now + 2);
    }
    if (!requested && now < next_sync && next_sync - now <= 900) return;
    requested = false;
    running = true;
    status = "官方待办同步中";
    if (xTaskCreate(Worker, "official_todos", 16384, nullptr, 3, nullptr) != pdPASS) {
        running = false;
        next_sync = now + 60;
        status = "官方待办同步内存不足";
    }
}
std::string Status() {
    std::lock_guard lock(mutex);
    return status;
}
} // namespace official
