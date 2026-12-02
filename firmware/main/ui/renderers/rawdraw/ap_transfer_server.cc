#include "common/management_session.h"
#include "common/agenda_settings.h"
#include "common/sync_policy.h"
/**
 * @file ap_transfer_server.cc
 * @brief WiFi AP + HTTP Server implementation for image transfer
 */

#include "ap_transfer_server.h"
#include "application.h"
#include "common/photo_storage.h"
#include "common/planner.h"
#include "common/official_todos.h"
#include "common/time_zone.h"
#include "common/voice_settings.h"
#include "common/voice_contract.h"
#include "common/outlook_sync.h"
#include "common/calendar_bulletin.h"
#include "common/reminders.h"
#include <ctime>
#include "settings.h"
#include "wifi_manager.h"

#include <esp_log.h>
#include <esp_wifi.h>
#include <esp_event.h>
#include <esp_netif.h>
#include <esp_mac.h>
#include <esp_random.h>
#include <esp_spiffs.h>
#include <esp_timer.h>
#include <esp_err.h>
#include <lwip/ip_addr.h>
#include <lwip/sockets.h>
#include <cJSON.h>

#include <cmath>
#include <cstring>
#include <cstdio>
#include <memory>
#include <mutex>
#include <cstdlib>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

namespace rawdraw {

namespace {
static const char* kTag = "ApTransferServer";

// AP configuration
constexpr const char* kApSsid = "InkScreen-AP";
constexpr const char* kApIp = "192.168.4.1";
constexpr int64_t kUploadDeadlineUs = 45LL * 1000 * 1000;
constexpr const char* kGalleryNamespace = "gallery";
constexpr const char* kSlideshowIntervalKey = "slide_min";

// Screen dimensions
constexpr int kScreenWidth = 400;
constexpr int kScreenHeight = 300;
constexpr size_t kImage1bppSize = kScreenWidth * kScreenHeight / 8;
constexpr size_t kImage2bppSize = kScreenWidth * kScreenHeight * 2 / 8;

// Embedded HTML. Kept self-contained because the ESP-IDF HTTP server serves
// this page from flash while the device is in AP mode.
const char kUploadHtml[] =
#include "gallery_web.inc"
;

bool SessionCookieValid(httpd_req_t* req) {
    const auto length = httpd_req_get_hdr_value_len(req, "Cookie");
    std::string cookies;
    if (length && length <= 4096) {
        cookies.resize(length + 1);
        if (httpd_req_get_hdr_value_str(req, "Cookie", cookies.data(), cookies.size()) == ESP_OK)
            cookies.resize(length);
        else cookies.clear();
    }
    return management::Authorized(cookies);
}

cJSON* ReadJsonBody(httpd_req_t* req, size_t limit = 2048, bool reject_escaped_nul = false) {
    if (!req || req->content_len == 0 || req->content_len > limit) return nullptr;
    char* buf = static_cast<char*>(calloc(1, req->content_len + 1));
    if (!buf) return nullptr;
    size_t received = 0;
    const int64_t deadline = esp_timer_get_time() + 15LL * 1000 * 1000;
    while (received < req->content_len && esp_timer_get_time() < deadline) {
        int ret = httpd_req_recv(req, buf + received, req->content_len - received);
        if (ret <= 0) {
            free(buf);
            return nullptr;
        }
        received += static_cast<size_t>(ret);
    }
    cJSON* root = nullptr;
    if ((strcmp(req->uri, "/api/session") == 0 || SessionCookieValid(req)) &&
        received == req->content_len && !memchr(buf, 0, received) &&
        !(reject_escaped_nul && strstr(buf, "\\u0000"))) {
        root = cJSON_ParseWithLengthOpts(buf, received + 1, nullptr, true);
    }
    free(buf);
    return root;
}

void CloseCurrentSession(httpd_req_t* req) {
    if (!req || !req->handle) return;
    const int sockfd = httpd_req_to_sockfd(req);
    if (sockfd < 0) return;
    esp_err_t err = httpd_sess_trigger_close(req->handle, sockfd);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(kTag, "httpd_sess_trigger_close(%d) failed: %s",
                 sockfd, esp_err_to_name(err));
    }
}

esp_err_t SendPage(httpd_req_t* req, const char* html, size_t length) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    const esp_err_t result = httpd_resp_send(req, req->method == HTTP_HEAD ? nullptr : html, length);
    CloseCurrentSession(req);
    return result;
}

esp_err_t SendJson(httpd_req_t* req, const char* json) {
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Connection", "close");
    const esp_err_t result = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    CloseCurrentSession(req);
    return result;
}

void CopyJsonString(cJSON* root, const char* key, char* out, size_t out_size) {
    if (!root || !key || !out || out_size == 0) return;
    cJSON* item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsString(item) && item->valuestring) {
        strlcpy(out, item->valuestring, out_size);
    }
}

}  // namespace

ApTransferServer::ApTransferServer() {
    ESP_LOGI(kTag, "ApTransferServer created");
}

ApTransferServer::~ApTransferServer() {
    Stop();
    ESP_LOGI(kTag, "ApTransferServer destroyed");
}

void ApTransferServer::Start() {
    std::lock_guard<std::recursive_mutex> lock(lifecycle_mutex_);
    if (running_ || starting_) {
        ESP_LOGW(kTag, "Server already running");
        return;
    }

    ESP_LOGI(kTag, "Starting AP Transfer Server async");
    MarkActivity();
    mode_ = TransferMode::kAp;
    starting_ = true;
    BaseType_t ok = xTaskCreate(&ApTransferServer::StartTask,
                                "ap_transfer_start",
                                16384,
                                this,
                                5,
                                &start_task_);
    if (ok != pdPASS) {
        starting_ = false;
        start_task_ = nullptr;
        mode_ = TransferMode::kNone;
        ESP_LOGE(kTag, "Failed to create AP start task");
        NotifyState(kError, "Start task failed");
    }
}

bool ApTransferServer::StartLan(const std::string& ip_address) {
    std::lock_guard<std::recursive_mutex> lock(lifecycle_mutex_);
    if (ip_address.empty() || ip_address == "0.0.0.0") {
        ESP_LOGW(kTag, "LAN HTTP server start skipped: empty IP address");
        NotifyState(kError, "No WiFi IP");
        return false;
    }
    if (starting_ || (running_ && !IsLanMode())) return false;
    if (running_) {
        if (ap_ip_ == ip_address) return true;
        // DHCP assigned a different address. Drain handlers using the old
        // address before publishing the replacement.
        Stop();
    }
    MarkActivity();

    mode_ = TransferMode::kLan;
    ap_ip_ = ip_address;
    ESP_LOGI(kTag, "Starting LAN HTTP server at http://%s/", ap_ip_.c_str());
    if (!StartHttpServer()) {
        running_ = false;
        mode_ = TransferMode::kNone;
        NotifyState(kError, "网页服务启动失败");
        return false;
    }
    running_ = true;
    ready_mode_.store(TransferMode::kLan, std::memory_order_release);
    NotifyState(kApStarted, ap_ip_);
    return true;
}

void ApTransferServer::StartTask(void* arg) {
    auto* self = static_cast<ApTransferServer*>(arg);
    if (self) {
        ESP_LOGI(kTag, "AP start task running, stack watermark=%u",
                 static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
        vTaskDelay(pdMS_TO_TICKS(100));
        self->RunStartSequence();
        ESP_LOGI(kTag, "AP start task done, stack watermark=%u",
                 static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    }
    // Only after RunStartSequence() has returned: vTaskDelete(nullptr) never
    // returns, so a lock still held here would never be released.
    vTaskDelete(nullptr);
}

void ApTransferServer::RunStartSequence() {
    // Held for the whole bring-up so a concurrent Stop() waits for a
    // consistent state instead of tearing down half of it.
    std::lock_guard<std::recursive_mutex> lock(lifecycle_mutex_);
    start_task_ = nullptr;
    if (!starting_) {
        ESP_LOGI(kTag, "AP start task cancelled before WiFi init");
        return;
    }

    if (!StartAccessPoint()) {
        // Hand the radio back exactly as it was found; the suspended station
        // otherwise stays unhooked from its event handlers for good.
        ReleaseAccessPoint();
        running_ = false;
        starting_ = false;
        mode_ = TransferMode::kNone;
        NotifyState(kError, "热点启动失败");
        return;
    }

    if (!StartHttpServer()) {
        ReleaseAccessPoint();
        running_ = false;
        starting_ = false;
        mode_ = TransferMode::kNone;
        NotifyState(kError, "网页服务启动失败");
        return;
    }

    running_ = true;
    starting_ = false;
    ready_mode_.store(TransferMode::kAp, std::memory_order_release);
    NotifyState(kApStarted, GetApIp());
}

// Called from the app task and the destructor.
// Serialized: two overlapping calls used to both pass the server_ check and
// both call httpd_stop() on the same handle.
void ApTransferServer::Stop() {
    std::lock_guard<std::recursive_mutex> lock(lifecycle_mutex_);
    if (!running_ && !starting_ && server_ == nullptr && ap_netif_ == nullptr &&
        !ap_owns_radio_) {
        return;
    }

    ESP_LOGI(kTag, "Stopping AP Transfer Server");
    const TransferMode old_mode = mode_;
    starting_ = false;
    start_task_ = nullptr;

    management::Close();
    ready_mode_.store(TransferMode::kNone, std::memory_order_release);
    if (httpd_handle_t server = std::exchange(server_, nullptr)) {
        httpd_stop(server);
    }

    if (old_mode == TransferMode::kAp || ap_owns_radio_) {
        ReleaseAccessPoint();
    }

    running_ = false;
    mode_ = TransferMode::kNone;
    NotifyState(kStopped, "Server stopped");
}

// Undo StartAccessPoint(): give the driver back to the station that was
// suspended for it, or switch it off if there is none. Reconnecting
// unconditionally used to leave a radio running in station mode that
// WifiManager did not know about (so nothing ever stopped it), with power
// save still disabled from the AP configuration.
void ApTransferServer::ReleaseAccessPoint() {
    if (!ap_owns_radio_) {
        return;
    }
    ap_owns_radio_ = false;
    ESP_LOGI(kTag, "Returning WiFi to STA mode");
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "esp_wifi_set_mode(STA) failed: %s", esp_err_to_name(err));
    }
    if (WifiManager::GetInstance().ResumeStationAfterExternalAp()) {
        err = esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "esp_wifi_set_ps(MIN_MODEM) failed: %s", esp_err_to_name(err));
        }
    } else {
        ESP_LOGI(kTag, "No station to hand the radio back to; stopping it");
        err = esp_wifi_stop();
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT &&
            err != ESP_ERR_WIFI_NOT_STARTED) {
            ESP_LOGW(kTag, "esp_wifi_stop after AP failed: %s", esp_err_to_name(err));
        }
    }
    if (ap_netif_) {
        esp_netif_destroy_default_wifi(ap_netif_);
        ap_netif_ = nullptr;
    }
}

bool ApTransferServer::StartAccessPoint() {
    // Without the driver, esp-netif and the default event loop (the Wi-Fi
    // switch has been off since boot), esp_netif_create_default_wifi_ap()
    // below aborts the device instead of returning an error.
    if (!WifiManager::GetInstance().IsInitialized()) {
        ESP_LOGE(kTag, "AP transfer needs the Wi-Fi driver; not initialized");
        return false;
    }
    // The raw esp_wifi_* calls below are the sanctioned handoff, not a bypass:
    // Suspend/ResumeStationForExternalAp() unhook WifiManager's event handlers
    // and reconnect timers for the duration, so the driver has exactly one
    // owner at a time. Anything that touches esp_wifi_* outside such a pair
    // desynchronizes WifiManager's view of the radio.
    if (esp_netif_get_handle_from_ifkey("WIFI_AP_DEF") != nullptr) {
        ESP_LOGE(kTag, "Another service owns the default Wi-Fi AP interface");
        return false;
    }
    WifiManager::GetInstance().SuspendStationForExternalAp();
    ap_owns_radio_ = true;

    // AP mode is entered from several states: normal STA, user-disabled WiFi,
    // and after long idle/sleep. Stop any stale WiFi activity first so the AP
    // beacon is backed by a fresh driver state instead of a half-suspended STA.
    esp_err_t err = esp_wifi_scan_stop();
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED && err != ESP_ERR_WIFI_STATE) {
        ESP_LOGW(kTag, "esp_wifi_scan_stop before AP failed: %s", esp_err_to_name(err));
    }
    err = esp_wifi_disconnect();
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED && err != ESP_ERR_WIFI_CONN) {
        ESP_LOGW(kTag, "esp_wifi_disconnect before AP failed: %s", esp_err_to_name(err));
    }
    err = esp_wifi_stop();
    if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED) {
        ESP_LOGW(kTag, "esp_wifi_stop before AP failed: %s", esp_err_to_name(err));
    }
    vTaskDelay(pdMS_TO_TICKS(120));

    if (ap_netif_) {
        esp_netif_destroy_default_wifi(ap_netif_);
        ap_netif_ = nullptr;
    }

    // Create AP netif
    if (!ap_netif_) {
        ap_netif_ = esp_netif_create_default_wifi_ap();
    }
    if (!ap_netif_) {
        ESP_LOGE(kTag, "Failed to create AP netif");
        return false;
    }

    // Configure IP: 192.168.4.1
    esp_netif_ip_info_t ip_info;
    IP4_ADDR(&ip_info.ip, 192, 168, 4, 1);
    IP4_ADDR(&ip_info.gw, 192, 168, 4, 1);
    IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);

    err = esp_netif_dhcps_stop(ap_netif_);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "esp_netif_dhcps_stop failed: %s", esp_err_to_name(err));
    }
    err = esp_netif_set_ip_info(ap_netif_, &ip_info);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_netif_set_ip_info failed: %s", esp_err_to_name(err));
        return false;
    }
    err = esp_netif_dhcps_start(ap_netif_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_netif_dhcps_start failed: %s", esp_err_to_name(err));
        return false;
    }

    // RF must be on to continuously supply the hardware RNG with entropy.
    // STA mode does not join a network here: its owner is suspended.
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_start() != ESP_OK) {
        ESP_LOGE(kTag, "Could not enable radio for hotspot pairing");
        return false;
    }
    uint8_t random[16];
    esp_fill_random(random, sizeof(random));
    if (esp_wifi_stop() != ESP_OK) return false;
    static constexpr char alphabet[] = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
    static_assert(sizeof(alphabet) == 33);
    char password[17]{};
    for (size_t i = 0; i < 16; ++i) {
        password[i] = alphabet[random[i] & 31];
    }


    // WifiManager initializes the Wi-Fi driver with NVS storage disabled.
    wifi_config_t wifi_config = {};
    strcpy((char*)wifi_config.ap.ssid, kApSsid);
    wifi_config.ap.ssid_len = strlen(kApSsid);
    wifi_config.ap.max_connection = 4;
    wifi_config.ap.channel = 1;
    memcpy(wifi_config.ap.password, password, sizeof(password));
    wifi_config.ap.authmode = WIFI_AUTH_WPA2_PSK;

    ESP_LOGI(kTag, "Setting WiFi AP mode");
    err = esp_wifi_set_mode(WIFI_MODE_AP);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_wifi_set_mode(AP) failed: %s", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(kTag, "Setting WiFi AP config");
    err = esp_wifi_set_config(WIFI_IF_AP, &wifi_config);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_wifi_set_config(AP) failed: %s", esp_err_to_name(err));
        return false;
    }
    err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "esp_wifi_set_ps(NONE) failed: %s", esp_err_to_name(err));
    }
    esp_err_t start_err = esp_wifi_start();
    if (start_err != ESP_OK) {
        ESP_LOGE(kTag, "esp_wifi_start failed: %s", esp_err_to_name(start_err));
        return false;
    }

    // esp_wifi_start posts the AP-start event asynchronously. Binding a TCP
    // socket can succeed on loopback before the radio interface has its IP
    // and DHCP is serving leases. Advertise the URL only after all are ready.
    for (int attempt = 0; attempt < 100; ++attempt) {
        esp_netif_ip_info_t actual{};
        esp_netif_dhcp_status_t dhcp;
        if (esp_netif_is_netif_up(ap_netif_) &&
            esp_netif_get_ip_info(ap_netif_, &actual) == ESP_OK && actual.ip.addr == ip_info.ip.addr &&
            esp_netif_dhcps_get_status(ap_netif_, &dhcp) == ESP_OK && dhcp == ESP_NETIF_DHCP_STARTED) {
            ap_ip_ = kApIp;

            if (hotspot_password_callback_) hotspot_password_callback_(password);
            ESP_LOGI(kTag, "AP and DHCP ready: SSID=%s, IP=%s", kApSsid, ap_ip_.c_str());
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    ESP_LOGE(kTag, "AP did not acquire its configured IP and DHCP server");
    return false;
}

bool ApTransferServer::StartHttpServer() {
    session_id_.fetch_add(1, std::memory_order_release);
    static const httpd_uri_t routes[] = {
        {.uri = "/api/session", .method = HTTP_POST, .handler = SessionHandler, .user_ctx = nullptr},
        {.uri = "/manage.js", .method = HTTP_GET, .handler = ClientScriptHandler, .user_ctx = nullptr},
        {.uri = "/", .method = HTTP_GET, .handler = IndexHandler, .user_ctx = nullptr},
        {.uri = "/", .method = HTTP_HEAD, .handler = IndexHandler, .user_ctx = nullptr},
        {.uri = "/gallery", .method = HTTP_GET, .handler = GalleryPageHandler, .user_ctx = nullptr},
        {.uri = "/gallery", .method = HTTP_HEAD, .handler = GalleryPageHandler, .user_ctx = nullptr},
        {.uri = "/gallery/", .method = HTTP_GET, .handler = GalleryPageHandler, .user_ctx = nullptr},
        {.uri = "/gallery/", .method = HTTP_HEAD, .handler = GalleryPageHandler, .user_ctx = nullptr},
        {.uri = "/planner", .method = HTTP_GET, .handler = PlannerPageHandler, .user_ctx = nullptr},
        {.uri = "/planner", .method = HTTP_HEAD, .handler = PlannerPageHandler, .user_ctx = nullptr},
        {.uri = "/planner/", .method = HTTP_GET, .handler = PlannerPageHandler, .user_ctx = nullptr},
        {.uri = "/planner/", .method = HTTP_HEAD, .handler = PlannerPageHandler, .user_ctx = nullptr},
        {.uri = "/voice", .method = HTTP_GET, .handler = VoicePageHandler, .user_ctx = nullptr},
        {.uri = "/voice", .method = HTTP_HEAD, .handler = VoicePageHandler, .user_ctx = nullptr},
        {.uri = "/voice/", .method = HTTP_GET, .handler = VoicePageHandler, .user_ctx = nullptr},
        {.uri = "/voice/", .method = HTTP_HEAD, .handler = VoicePageHandler, .user_ctx = nullptr},
        {.uri = "/api/voice/settings", .method = HTTP_GET, .handler = VoiceConfigHandler, .user_ctx = nullptr},
        {.uri = "/api/voice/settings", .method = HTTP_POST, .handler = VoiceConfigHandler, .user_ctx = nullptr},
        {.uri = "/calendar", .method = HTTP_GET, .handler = OutlookPageHandler, .user_ctx = nullptr},
        {.uri = "/api/calendar/bulletin",
         .method = HTTP_GET,
         .handler = CalendarBulletinHandler,
         .user_ctx = nullptr},
        {.uri = "/api/calendar/bulletin",
         .method = HTTP_POST,
         .handler = CalendarBulletinHandler,
         .user_ctx = nullptr},
        {.uri = "/api/outlook/events", .method = HTTP_GET, .handler = OutlookEventsHandler, .user_ctx = nullptr},
        {.uri = "/api/outlook/events",
         .method = HTTP_POST,
         .handler = OutlookEventsHandler,
         .user_ctx = nullptr},
        {.uri = "/api/outlook", .method = HTTP_GET, .handler = OutlookConfigHandler, .user_ctx = nullptr},
        {.uri = "/api/outlook", .method = HTTP_POST, .handler = OutlookConfigHandler, .user_ctx = nullptr},
        {.uri = "/api/agenda/settings", .method = HTTP_GET, .handler = AgendaConfigHandler, .user_ctx = nullptr},
        {.uri = "/api/agenda/settings",
         .method = HTTP_POST,
         .handler = AgendaConfigHandler,
         .user_ctx = nullptr},
        {.uri = "/api/official", .method = HTTP_GET, .handler = OfficialConfigHandler, .user_ctx = nullptr},
        {.uri = "/api/official", .method = HTTP_POST, .handler = OfficialConfigHandler, .user_ctx = nullptr},
        {.uri = "/api/tasks", .method = HTTP_GET, .handler = PlannerTasksHandler, .user_ctx = nullptr},
        {.uri = "/api/tasks", .method = HTTP_POST, .handler = PlannerTasksHandler, .user_ctx = nullptr},
        {.uri = "/upload", .method = HTTP_POST, .handler = UploadHandler, .user_ctx = nullptr},
        {.uri = "/status", .method = HTTP_GET, .handler = StatusHandler, .user_ctx = nullptr},
        {.uri = "/settings", .method = HTTP_GET, .handler = SettingsHandler, .user_ctx = nullptr},
        {.uri = "/settings", .method = HTTP_POST, .handler = SettingsHandler, .user_ctx = nullptr},
        {.uri = "/photos", .method = HTTP_GET, .handler = PhotosHandler, .user_ctx = nullptr},
        {.uri = "/photo", .method = HTTP_GET, .handler = PhotoHandler, .user_ctx = nullptr},
        {.uri = "/photo", .method = HTTP_DELETE, .handler = PhotoHandler, .user_ctx = nullptr},
        {.uri = "/photo/meta", .method = HTTP_POST, .handler = PhotoMetaHandler, .user_ctx = nullptr},
        {.uri = "/photos/layout", .method = HTTP_POST, .handler = PhotoLayoutHandler, .user_ctx = nullptr},
        {.uri = "/photos/move", .method = HTTP_POST, .handler = PhotoMoveHandler, .user_ctx = nullptr},
        {.uri = "/photo/show", .method = HTTP_POST, .handler = PhotoShowHandler, .user_ctx = nullptr},
    };
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = sizeof(routes) / sizeof(routes[0]);
    // Modern browsers send language lists, client hints and sometimes cookies
    // for a reused private IP. IDF allocates its header scratch buffer on demand.
    config.max_req_hdr_len = 8192;
    config.max_open_sockets = 4;
    config.stack_size = 16384; // TLS collection discovery and NVS configuration run on this task.
    // Per-recv wait. httpd_stop() on the app task waits for the handler in
    // progress, so this (together with the upload's overall deadline) bounds
    // how long a stalled client can hold the supervisor loop.
    config.recv_wait_timeout = 10;
    config.send_wait_timeout = 10;
    config.lru_purge_enable = true;
    config.global_user_ctx = this;
    config.global_user_ctx_free_fn = [](void*) {};

    httpd_handle_t server = nullptr;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "Failed to start HTTP server: %s", esp_err_to_name(err));
        return false;
    }
    for (const auto& route : routes) {
        httpd_uri_t guarded = route;
        guarded.handler = ManagementRequest;
        guarded.user_ctx = const_cast<httpd_uri_t*>(&route);
        const esp_err_t registration = httpd_register_uri_handler(server, &guarded);
        if (registration != ESP_OK) {
            ESP_LOGE(kTag, "Cannot register %s (%s)", route.uri, esp_err_to_name(registration));
            httpd_stop(server);
            return false;
        }
    }
    server_ = server;
    ESP_LOGI(kTag, "HTTP server started at http://%s/", ap_ip_.c_str());
    return true;
}

namespace {
bool VoiceHeaderIs(httpd_req_t* req, const char* name, const char* expected) {
    char value[64];
    return httpd_req_get_hdr_value_str(req, name, value, sizeof(value)) == ESP_OK &&
           strcmp(value, expected) == 0;
}

esp_err_t VoiceReply(httpd_req_t* req, const char* status, const char* body) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    return SendJson(req, body);
}

const char* VoiceString(const cJSON* object, const char* field) {
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(object, field);
    return cJSON_IsString(value) ? value->valuestring : nullptr;
}

}  // namespace

esp_err_t ApTransferServer::VoicePageHandler(httpd_req_t* req) {
    static constexpr char page[] =
#include "voice_web.inc"
    ;
    httpd_resp_set_hdr(req, "Content-Security-Policy",
        "default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'unsafe-inline'; "
        "connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    return SendPage(req, page, sizeof(page) - 1);
}

esp_err_t ApTransferServer::OutlookPageHandler(httpd_req_t* req) {
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/planner#calendar");
    return httpd_resp_send(req, nullptr, 0);
}

esp_err_t ApTransferServer::ManagementRequest(httpd_req_t* req) {
    const auto& route = *static_cast<const httpd_uri_t*>(req->user_ctx);
    auto* self = static_cast<ApTransferServer*>(httpd_get_global_user_ctx(req->handle));
    if (!self || !self->IsRunning() || !management::Active())
        return VoiceReply(req, "403 Forbidden", R"({"error":"请先在设备上打开网页管理"})");
    const auto& host = self->GetApIp();
    const auto origin = "http://" + host;
    if ((!VoiceHeaderIs(req, "Host", host.c_str()) && !VoiceHeaderIs(req, "Host", (host + ":80").c_str())) ||
        (httpd_req_get_hdr_value_len(req, "Origin") && !VoiceHeaderIs(req, "Origin", origin.c_str()) &&
         !VoiceHeaderIs(req, "Origin", (origin + ":80").c_str())))
        return VoiceReply(req, "403 Forbidden", R"({"error":"请使用设备屏幕上的管理地址"})");
    if (req->method != HTTP_GET && req->method != HTTP_HEAD && !VoiceHeaderIs(req, "X-Note4c-UI", "1"))
        return VoiceReply(req, "403 Forbidden", R"({"error":"请从设备管理页面提交"})");
    req->user_ctx = self;
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (route.handler == SessionHandler) return SessionHandler(req);
    if (!SessionCookieValid(req)) {
        if (route.handler == IndexHandler || route.handler == PlannerPageHandler || route.handler == OutlookPageHandler ||
            route.handler == GalleryPageHandler || route.handler == VoicePageHandler) {
            static constexpr char page[] =
#include "manage_login.inc"
            ;
            return SendPage(req,page,sizeof(page)-1);
        }
        return VoiceReply(req, "401 Unauthorized", R"({"error":"本次管理授权已失效，请重新输入屏幕编辑码"})");
    }
    self->MarkActivity();
    return route.handler(req);
}

esp_err_t ApTransferServer::SessionHandler(httpd_req_t* req) {
    if (!VoiceHeaderIs(req,"Content-Type","application/json"))
        return VoiceReply(req,"415 Unsupported Media Type",R"({"error":"需要 JSON 请求"})");
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> body(ReadJsonBody(req,128,true),cJSON_Delete);
    const auto* code = VoiceString(body.get(),"code");
    const auto session = code ? management::Unlock(code) : "";
    if (session.empty()) return VoiceReply(req,"403 Forbidden",R"({"error":"编辑码无效。连续输错可在设备上退出并重新进入网页管理。"})");
    const auto cookie = "note4c_session=" + session + "; Path=/; HttpOnly; SameSite=Strict";
    httpd_resp_set_hdr(req,"Set-Cookie",cookie.c_str());
    return VoiceReply(req,"200 OK",R"({"ok":true})");
}

esp_err_t ApTransferServer::ClientScriptHandler(httpd_req_t* req) {
    static constexpr char script[] = R"JS(
function manageSaved(target,message){const note=document.createElement('span');note.className='saved-note';note.textContent=message;target.replaceChildren(note)}
async function manageFetch(path,options={}) {
 const target=new URL(path,location.href);
 if(target.origin!==location.origin)throw Error('管理请求地址无效');
 const headers=new Headers(options.headers);
 if(options.method && !['GET','HEAD'].includes(options.method.toUpperCase()))headers.set('X-Note4c-UI','1');
 const res=await fetch(target,{...options,headers,credentials:'same-origin',cache:'no-store'});
 if(res.status===401){location.reload();throw Error('请重新输入网页编辑码')}
 return res;
}
)JS";
    httpd_resp_set_type(req,"application/javascript; charset=utf-8");
    return httpd_resp_send(req,script,sizeof(script)-1);
}

esp_err_t ApTransferServer::CalendarBulletinHandler(httpd_req_t* req){
    const auto now=time(nullptr);
    if(req->method==HTTP_POST) {
        if(!VoiceHeaderIs(req,"Content-Type","application/json"))
            return VoiceReply(req,"415 Unsupported Media Type",R"({"error":"需要 JSON 请求"})");
        std::unique_ptr<cJSON,decltype(&cJSON_Delete)> body(ReadJsonBody(req,1024,true),cJSON_Delete);
        const auto* text=cJSON_GetObjectItemCaseSensitive(body.get(),"text");
        const auto* ttl=cJSON_GetObjectItemCaseSensitive(body.get(),"ttl_minutes");
        if(!cJSON_IsString(text) || (ttl && (!cJSON_IsNumber(ttl) || ttl->valuedouble!=ttl->valueint)) ||
           !bulletin::Publish(text->valuestring,ttl?ttl->valueint:60,now))
            return VoiceReply(req,"400 Bad Request",R"({"error":"请检查设备时间、资讯文本（最多120字节）及有效期（1–1440分钟）"})");
    }
    auto current=bulletin::Current(now);
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> row(cJSON_CreateObject(),cJSON_Delete);
    if(!row || !cJSON_AddStringToObject(row.get(),"text",current.text.c_str()) ||
       !cJSON_AddNumberToObject(row.get(),"received",current.received) ||
       !cJSON_AddNumberToObject(row.get(),"expires",current.expires))
        return VoiceReply(req,"503 Service Unavailable",R"({"error":"内存不足"})");
    std::unique_ptr<char,decltype(&cJSON_free)> json(cJSON_PrintUnformatted(row.get()),cJSON_free);
    if(!json)return VoiceReply(req,"503 Service Unavailable",R"({"error":"内存不足"})");
    return VoiceReply(req,"200 OK",json.get());
}

esp_err_t ApTransferServer::OutlookEventsHandler(httpd_req_t* req) {
    if (req->method==HTTP_GET) {
        const auto data=outlook::EditorState(httpd_req_get_url_query_len(req)==0);
        if (data.empty()) return VoiceReply(req,"503 Service Unavailable",R"({"error":"缓存读取失败"})");
        return VoiceReply(req,"200 OK",data.c_str());
    }
    if (!VoiceHeaderIs(req,"Content-Type","application/json"))
        return VoiceReply(req,"415 Unsupported Media Type",R"({"error":"需要 JSON 请求"})");
    std::unique_ptr<cJSON,decltype(&cJSON_Delete)> body(ReadJsonBody(req,96*1024,true),cJSON_Delete);
    if (!cJSON_IsObject(body.get())) return VoiceReply(req,"400 Bad Request",R"({"error":"请求无效"})");
    std::unique_ptr<char,decltype(&cJSON_free)> json(cJSON_PrintUnformatted(body.get()),cJSON_free);
    std::string error;
    if (!json) return VoiceReply(req,"503 Service Unavailable",R"({"error":"内存不足"})");
    if (!outlook::Submit(json.get(),error)) {
        // All validation errors are local fixed messages.
        return VoiceReply(req,"409 Conflict",("{\"error\":\""+error+"\"}").c_str());
    }
    return VoiceReply(req,"202 Accepted",R"({"accepted":true})");
}

esp_err_t ApTransferServer::OutlookConfigHandler(httpd_req_t* req) {
    if (agenda::calendar_scope != 0) return VoiceReply(req,"409 Conflict",R"({"error":"请先选择 Outlook 并保存同步设置"})");
    if (req->method == HTTP_GET) {
        auto state = outlook::LoginState();
        return state.empty() ? VoiceReply(req,"503 Service Unavailable","{}") : VoiceReply(req,"200 OK",state.c_str());
    }
    if (!VoiceHeaderIs(req,"Content-Type","application/json"))
        return VoiceReply(req,"415 Unsupported Media Type",R"({"error":"需要 JSON 请求"})");
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> body(ReadJsonBody(req,256,true),cJSON_Delete);
    const char* op = VoiceString(body.get(),"op");
    const char* id = VoiceString(body.get(),"client_id");
    if (op && !strcmp(op,"login")) {
        if (!static_cast<ApTransferServer*>(req->user_ctx)->IsLanMode() || !WifiManager::GetInstance().IsConnected())
            return VoiceReply(req,"409 Conflict",R"({"error":"请让设备连接可上网的 Wi-Fi，再通过局域网打开网页管理"})");
        if (!outlook::Request(true)) return VoiceReply(req,"409 Conflict",R"({"error":"请先保存应用 ID，或等当前同步结束后重试"})");
    } else if (op && !strcmp(op,"forget")) {
        if (!outlook::Forget()) return VoiceReply(req,"409 Conflict",R"({"error":"请在同步结束后重试解除绑定"})");
    } else if (!op || strcmp(op,"client") || !id || !outlook::SetClient(id)) {
        return VoiceReply(req,"400 Bad Request",R"({"error":"请检查应用 ID，已绑定的设备须先解除绑定"})");
    }
    return VoiceReply(req,"200 OK",R"({"ok":true})");
}

esp_err_t ApTransferServer::VoiceConfigHandler(httpd_req_t* req) {

    voice::ProviderConfig old;
    std::string error;
    const auto state = voice::ReadProviderConfig(old, error);
    if (req->method == HTTP_GET) {
        std::unique_ptr<cJSON, decltype(&cJSON_Delete)> result(cJSON_CreateObject(), cJSON_Delete);
        if (!result ||
            !cJSON_AddBoolToObject(result.get(), "configured", state == voice::ConfigState::Ready) ||
            !cJSON_AddBoolToObject(result.get(), "unreadable", state == voice::ConfigState::Error) ||
            !cJSON_AddBoolToObject(result.get(), "mock", old.allow_lan_mock) ||
            !cJSON_AddBoolToObject(result.get(), "cache_reminders", old.cache_hours > 0) ||
            !cJSON_AddNumberToObject(result.get(), "cache_hours", old.cache_hours) ||
            !cJSON_AddBoolToObject(result.get(), "full_urls", old.full_urls) ||
            !cJSON_AddStringToObject(result.get(), "asr_protocol", old.openai_asr ? "openai" : "deepseek") ||
            !cJSON_AddStringToObject(result.get(), "tts_protocol", old.openai_tts ? "openai" : "deepseek") ||
            !cJSON_AddStringToObject(result.get(), "asr_model", old.asr_model.c_str()) ||
            !cJSON_AddStringToObject(result.get(), "tts_model", old.tts_model.c_str()) ||
            !cJSON_AddStringToObject(result.get(), "tts_voice", old.tts_voice.c_str()) ||
            !cJSON_AddStringToObject(result.get(), "tts_url", old.tts_url.c_str()) ||
            !cJSON_AddBoolToObject(result.get(), "has_tts_key", !old.tts_key.empty()) ||
            !cJSON_AddBoolToObject(result.get(), "has_speech_key", !old.SpeechKey().empty()) ||
            !cJSON_AddStringToObject(result.get(), "audio_base", old.audio_base.c_str()) ||
            !cJSON_AddStringToObject(result.get(), "chat_base", old.chat_base.c_str()) ||
            !cJSON_AddStringToObject(result.get(), "chat_model", old.chat_model.c_str()) ||
            !cJSON_AddBoolToObject(result.get(), "has_audio_key", !old.audio_key.empty()) ||
            !cJSON_AddBoolToObject(result.get(), "shared_key", !old.audio_key.empty() && old.audio_key == old.chat_key) ||
            !cJSON_AddBoolToObject(result.get(), "has_chat_key", !old.chat_key.empty())) {
            return VoiceReply(req, "500 Internal Server Error", R"({"error":"内存不足"})");
        }
        size_t total = 0, used = 0;
        if (esp_spiffs_info("assets", &total, &used) == ESP_OK && used <= total) {
            cJSON_AddNumberToObject(result.get(), "storage_total", total);
            cJSON_AddNumberToObject(result.get(), "storage_free", total - used);
        }
        std::unique_ptr<char, decltype(&cJSON_free)> json(cJSON_PrintUnformatted(result.get()), cJSON_free);
        if (!json) return VoiceReply(req, "500 Internal Server Error", R"({"error":"内存不足"})");
        return VoiceReply(req, "200 OK", json.get());
    }

    if (!VoiceHeaderIs(req, "Content-Type", "application/json")) {
        return VoiceReply(req, "415 Unsupported Media Type", R"({"error":"需要 JSON 请求"})");
    }
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> body(ReadJsonBody(req, 4096, true), cJSON_Delete);
    const char* op = VoiceString(body.get(), "op");
    if (op && strcmp(op, "clear") == 0) {
        if (!voice::ClearProviderConfig(error)) {
            return VoiceReply(req, "500 Internal Server Error", R"({"error":"配置清除失败"})");
        }
        return VoiceReply(req, "200 OK", R"({"ok":true})");
    }
    const char* audio_base = VoiceString(body.get(), "audio_base");
    const char* chat_base = VoiceString(body.get(), "chat_base");
    const char* model = VoiceString(body.get(), "chat_model");
    const char* audio_key = VoiceString(body.get(), "audio_key");
    const char* chat_key = VoiceString(body.get(), "chat_key");
    const cJSON* mock = cJSON_GetObjectItemCaseSensitive(body.get(), "mock");
    const cJSON* use_chat_key = cJSON_GetObjectItemCaseSensitive(body.get(), "use_chat_key");
    const cJSON* use_audio_key = cJSON_GetObjectItemCaseSensitive(body.get(), "use_audio_key");  // Older pages.
    const cJSON* cache = cJSON_GetObjectItemCaseSensitive(body.get(), "cache_reminders");
    if (!op || strcmp(op, "save") != 0 || !audio_base || !chat_base || !model ||
        !audio_key || !chat_key || !cJSON_IsBool(mock) || (!use_chat_key && !use_audio_key) ||
        (use_chat_key && !cJSON_IsBool(use_chat_key)) || (use_audio_key && !cJSON_IsBool(use_audio_key)) ||
        (cJSON_IsTrue(use_chat_key) && cJSON_IsTrue(use_audio_key)) || (cache && !cJSON_IsBool(cache))) {
        return VoiceReply(req, "400 Bad Request", R"({"error":"请填写完整配置"})");
    }
    if (state == voice::ConfigState::Error) {
        return VoiceReply(req, "409 Conflict", R"({"error":"旧配置读取失败，请先清除"})");
    }
    voice::ProviderConfig next;
    const auto* exact = cJSON_GetObjectItemCaseSensitive(body.get(), "full_urls");
    if (exact && !cJSON_IsBool(exact)) return VoiceReply(req,"400 Bad Request",R"({"error":"地址格式无效"})");
    next.full_urls = cJSON_IsTrue(exact);
    auto protocol = [&](const char* field, bool previous, bool& openai) {
        if (!cJSON_GetObjectItemCaseSensitive(body.get(), field)) { openai = previous; return true; }
        const char* value = VoiceString(body.get(), field);
        if (!value || (strcmp(value, "openai") && strcmp(value, "deepseek"))) return false;
        openai = !strcmp(value, "openai");
        return true;
    };
    if (!protocol("asr_protocol", old.openai_asr, next.openai_asr) ||
        !protocol("tts_protocol", old.openai_tts, next.openai_tts))
        return VoiceReply(req, "400 Bad Request", R"({"error":"语音协议无效"})");
    auto model_value = [&](const char* field, const std::string& fallback) -> std::string {
        auto value = VoiceString(body.get(), field);
        return value ? value : fallback;
    };
    if (next.openai_asr) next.asr_model = model_value("asr_model", old.asr_model);
    if (next.openai_tts) {
        next.tts_model = model_value("tts_model", old.tts_model);
        next.tts_voice = model_value("tts_voice", old.tts_voice);
    }
    if (next.full_urls || VoiceString(body.get(), "tts_protocol")) {
        if (const auto* tts = VoiceString(body.get(), "tts_url")) next.tts_url = tts;
        if (const auto* key = VoiceString(body.get(), "tts_key")) next.tts_key = key;
    }
    next.audio_base = audio_base;
    next.chat_base = chat_base;
    next.chat_model = model;
    next.audio_key = audio_key;
    next.chat_key = chat_key;
    next.allow_lan_mock = cJSON_IsTrue(mock);
    next.cache_hours = old.cache_hours;
    if (const auto* hours = cJSON_GetObjectItemCaseSensitive(body.get(), "cache_hours")) {
        if (!cJSON_IsNumber(hours) || hours->valuedouble != hours->valueint || !voice::ValidCacheHours(hours->valueint))
            return VoiceReply(req, "400 Bad Request", R"({"error":"请选择有效的提醒语音缓存时长"})");
        next.cache_hours = hours->valueint;
    } else if (cache) {
        // A cached copy of the old settings page can still submit its checkbox.
        next.cache_hours = cJSON_IsTrue(cache) ? (old.cache_hours ? old.cache_hours : voice::kLegacyCacheHours) : 0;
    }
    if (!voice::ValidateProviderConfig(next, error)) {
        return VoiceReply(req, "400 Bad Request", ("{\"error\":" + voice::contract::JsonString(error) + "}").c_str());
    }
    auto reuse = cJSON_IsTrue(use_chat_key) ? voice::KeyReuse::ChatForTranscription :
                cJSON_IsTrue(use_audio_key) ? voice::KeyReuse::TranscriptionForChat : voice::KeyReuse::Independent;
    if (!voice::ResolveProviderKeys(next, state == voice::ConfigState::Ready ? &old : nullptr, reuse, error)) {
        return VoiceReply(req, "400 Bad Request", ("{\"error\":" + voice::contract::JsonString(error) + "}").c_str());
    }
    if (!voice::SaveProviderConfig(next, error)) {
        return VoiceReply(req, "500 Internal Server Error", R"({"error":"保存失败，请检查长度及设备存储"})");
    }
    return VoiceReply(req, "200 OK", R"({"ok":true})");
}

esp_err_t ApTransferServer::IndexHandler(httpd_req_t* req) {
    static constexpr char page[] =
#include "management_web.inc"
    ;
    return SendPage(req, page, sizeof(page) - 1);
}

esp_err_t ApTransferServer::GalleryPageHandler(httpd_req_t* req) {
    return SendPage(req, kUploadHtml, sizeof(kUploadHtml) - 1);
}

esp_err_t ApTransferServer::PlannerPageHandler(httpd_req_t* req) {
    static constexpr char page[] =
#include "planner_web.inc"
#include "calendar_editor.inc"
        "</main></body></html>"
    ;
    return SendPage(req, page, sizeof(page) - 1);
}

esp_err_t ApTransferServer::AgendaConfigHandler(httpd_req_t* req) {
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (req->method == HTTP_GET) {
        char query[64]{}, id[24]{};
        if (httpd_req_get_url_query_str(req,query,sizeof(query))==ESP_OK &&
            httpd_query_key_value(query,"discovery",id,sizeof(id))==ESP_OK) {
            const auto data=agenda::DiscoveryStatus(atoi(id));
            return VoiceReply(req,"200 OK",data.c_str());
        }
        auto data = agenda::SettingsJson();
        if (data.empty()) return VoiceReply(req, "500 Internal Server Error", "{}");
        return VoiceReply(req, "200 OK", data.c_str());
    }
    if (!VoiceHeaderIs(req, "Content-Type", "application/json"))
        return VoiceReply(req, "415 Unsupported Media Type", "{}");
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> body(ReadJsonBody(req, 8192, true), cJSON_Delete);
    std::string error;
    const auto* op = body ? VoiceString(body.get(), "op") : nullptr;
    if (op && !strcmp(op, "discover")) {
        const auto* kind = VoiceString(body.get(), "kind");
        if (!kind || (strcmp(kind, "calendar") && strcmp(kind, "todo")))
            return VoiceReply(req, "400 Bad Request", "{}");
        int id = agenda::StartDiscovery(!strcmp(kind, "calendar"));
        if (!id) return VoiceReply(req,"409 Conflict",R"({"error":"设备已有查找任务，请稍后再试"})");
        return VoiceReply(req,"202 Accepted",("{\"discovery\":"+std::to_string(id)+"}").c_str());
    }
    planner::MigrationCounts queued;
    if (!body || !agenda::SaveSettings(body.get(), error, queued))
        return VoiceReply(req, "409 Conflict",
                          error.empty() ? R"({"error":"设置未保存"})"
                                        : ("{\"error\":\"" + error + "\"}").c_str());
    official::RequestSync();
    official::RequestSync(true);
    outlook::RefreshLinked();
    std::string response = "{\"saved\":true,\"queued_tasks\":" + std::to_string(queued.reminders) +
                           ",\"queued_events\":" + std::to_string(queued.events);
    if (!error.empty()) response += ",\"migration_error\":" + voice::contract::JsonString(error);
    return VoiceReply(req, "200 OK", (response + "}").c_str());
}
esp_err_t ApTransferServer::OfficialConfigHandler(httpd_req_t *req) {
    if (req->method == HTTP_GET)
        return VoiceReply(req, "200 OK", R"({"ok":true})");
    if (!VoiceHeaderIs(req, "Content-Type", "application/json"))
        return VoiceReply(req, "415 Unsupported Media Type", R"({"error":"需要 JSON 请求"})");
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> body(ReadJsonBody(req, 1024, true), cJSON_Delete);
    const auto *key = VoiceString(body.get(), "key");
    const auto *device = VoiceString(body.get(), "device");
    if (!key || !device || !official::Configure(key, device))
        return VoiceReply(req, "409 Conflict",
                          R"({"error":"请检查密钥和设备 ID，或在同步结束后重试"})");
    return VoiceReply(req, "200 OK", R"({"ok":true})");
}

esp_err_t ApTransferServer::PlannerTasksHandler(httpd_req_t* req) {
    auto reply = [req](const char* status, const char* json) {
        httpd_resp_set_status(req, status);
        SendJson(req, json);
        return ESP_OK;
    };
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (req->method == HTTP_GET) {
        std::vector<planner::Task> tasks;
        uint32_t revision = 0;
        if (!planner::ReadTasks(tasks, &revision, true)) {
            return reply("503 Service Unavailable", R"({"error":"无法读取设备存储"})");
        }
        // The page shows the device clock and its zone. The epoch is 0 until
        // SNTP (or the RTC) has supplied a plausible time.
        const time_t now = time(nullptr);
        const long long epoch = now >= 1577836800 ? static_cast<long long>(now) : 0;
        char prefix[160];
        snprintf(prefix, sizeof(prefix), "{\"revision\":%lu,\"utc_offset\":%d,\"epoch\":%lld,\"fold_cutoff\":%d,\"board_minutes\":%d,\"notice_seconds\":%d,\"tasks\":[",
                 static_cast<unsigned long>(revision), time_zone::OffsetMinutes(), epoch,
                 planner::AddDays(planner::Today(), -3), bulletin::RotationMinutes(), reminder::HoldSeconds());
        std::string response(prefix);
        char fields[320];
        char escaped[2 * planner::kMaxTitleBytes + 8];
        bool first = true;
        const int today=planner::Today(), minute=planner::LocalMinute();
        for (const auto& task : tasks) {
            if (task.kind == planner::ItemKind::Holiday) continue;
            cJSON* title = cJSON_CreateStringReference(task.title.c_str());
            const bool encoded = title && cJSON_PrintPreallocated(title, escaped, sizeof(escaped), false);
            cJSON_Delete(title);
            if (!encoded) return reply("500 Internal Server Error", R"({"error":"内存不足"})");
            snprintf(fields, sizeof(fields),
                     "%s{\"id\":%lu,\"date\":%d,\"minutes\":%d,\"end_date\":%d,\"end_minutes\":%d,\"done\":%s,\"completed_date\":%d,\"title\":",
                     first ? "" : ",", static_cast<unsigned long>(task.id), task.date, task.minutes,
                     task.end_date, task.end_minutes, task.done ? "true" : "false", task.completed_date);
            response += fields;
            response += escaped;
            if (planner::Overdue(task,today,minute)) response += ",\"overdue\":true";
            const bool calendar = task.kind == planner::ItemKind::Calendar;
            const bool bound = task.calendar == planner::CalendarLink::Linked;
            const bool dual = task.calendar != planner::CalendarLink::None;
            const char* source = dual ? (task.delivery == planner::Delivery::Local ? "outlook" : "both") :
                task.delivery == planner::Delivery::Local ? "local" : "official";
            const char* state = agenda::DeferredMigration(task) ? "deferred" : task.delivery == planner::Delivery::Sending ? "sending" :
                (dual && !bound) ? "queued" : task.delivery == planner::Delivery::Clean ? "synced" :
                task.delivery == planner::Delivery::Local ? "local" : "queued";
            snprintf(fields,sizeof(fields),R"(,"source":"%s","state":"%s","kind":"%s","linked":%s,"can_mirror":%s,"undated":%s)",
                     source,state,calendar ? "calendar" : "todo",bound?"true":"false",
                     !dual && task.cloud_id && planner::NeedsCalendar(task) ? "true":"false",task.undated?"true":"false");
            response += fields;
            response += std::string(",\"has_calendar\":") + (dual ? "true" : "false") +
                        ",\"calendar_active\":" + (task.cal_scope == agenda::calendar_scope ? "true" : "false") +
                        ",\"calendar_editable\":" + (!bound || !task.cal_scope || (!task.event_version.empty() && task.event_key.find('#') == std::string::npos) ? "true" : "false");
            if (task.delivery == planner::Delivery::Sending && !task.cloud_id)
                response += ",\"missing_receipt\":true";
            if (task.delivery == planner::Delivery::Sending && !task.cloud_id && (task.task_scope & 0x80000000u)) {
                response += ",\"receipt_candidates\":[";
                bool comma = false;
                for (const auto& copy : tasks) {
                    if (!planner::CanAttachDidaReceipt(task, copy)) continue;
                    if (comma) response += ',';
                    const auto suffix = copy.remote_key.substr(copy.remote_key.size() > 6 ? copy.remote_key.size() - 6 : 0);
                    response += "{\"id\":" + std::to_string(copy.id) + ",\"ref\":" + voice::contract::JsonString(suffix) + "}";
                    comma = true;
                }
                response += ']';
            }
            if (dual && !bound) response += ",\"calendar_pending\":true";
            if (task.delivery != planner::Delivery::Local && task.delivery != planner::Delivery::Clean)
                response += ",\"reminder_pending\":true";
            const bool paused = (dual && task.cal_scope != agenda::calendar_scope) ||
                                (task.delivery != planner::Delivery::Local && task.task_scope != agenda::reminder_scope);
            response += std::string(",\"paused\":") + (paused ? "true" : "false");
            if (bound && !task.cal_scope) response += ",\"calendar_key\":" + voice::contract::JsonString(task.event_key);
            response += std::string(",\"caldav\":") + (task.cal_scope && task.cal_scope != agenda::kNoService ? "true" : "false") +
                        ",\"reminder_service\":\"" +
                        (task.task_scope & 0x80000000u             ? "滴答清单"
                         : !agenda::OfficialScope(task.task_scope) ? "CalDAV 待办"
                                                                   : "极趣云") +
                        "\"";
            response += '}';
            first = false;
        }
        response += R"(],"official_status":)" + voice::contract::JsonString(official::Status());
        response += (official::Busy() || official::Due()) ? ",\"check_pending\":true}" : ",\"check_pending\":false}";
        return reply("200 OK", response.c_str());
    }

    char type[64]{};
    if (httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
        (strcmp(type, "application/json") != 0 && strncmp(type, "application/json;", 17) != 0)) {
        return reply("415 Unsupported Media Type", R"({"error":"需要 JSON 请求"})");
    }
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> body(ReadJsonBody(req, 8192, true), cJSON_Delete);
    const cJSON* op = cJSON_GetObjectItemCaseSensitive(body.get(), "op");
    if (!cJSON_IsString(op)) return reply("400 Bad Request", R"({"error":"操作无效"})");
    auto integer = [&body](const char* name, int64_t min, int64_t max, int64_t& out) {
        const cJSON* value = cJSON_GetObjectItemCaseSensitive(body.get(), name);
        if (!cJSON_IsNumber(value) || !std::isfinite(value->valuedouble) || value->valuedouble < min ||
            value->valuedouble > max || std::floor(value->valuedouble) != value->valuedouble) return false;
        out = static_cast<int64_t>(value->valuedouble);
        return true;
    };

    // The time itself comes only from SNTP once Wi-Fi is up; the page may
    // choose the fixed offset it is shown in.
    if (strcmp(op->valuestring, "notice_hold") == 0) {
        int64_t seconds;
        if (!integer("seconds", 0, reminder::kTimedHoldSeconds.back(), seconds) || !reminder::ValidHoldSeconds(seconds))
            return reply("400 Bad Request", R"({"error":"请选择有效的停留时间"})");
        if (!reminder::SetHoldSeconds(seconds))
            return reply("503 Service Unavailable", R"({"error":"提醒屏停留时间未保存，请重试"})");
        return reply("200 OK", R"({"success":true})");
    }
    if (strcmp(op->valuestring, "board_interval") == 0) {
        int64_t m;
        if (!integer("minutes", 5, 120, m) || !bulletin::SetRotationMinutes(m))
            return reply("400 Bad Request", R"({"error":"资讯轮播间隔未保存"})");
        return reply("200 OK", R"({"success":true})");
    }
    if (strcmp(op->valuestring, "timezone") == 0) {
        int64_t offset;
        if (!integer("utc_offset", -12 * 60, 14 * 60, offset) ||
            !Application::GetInstance().RequestTimeZoneChange(static_cast<int>(offset))) {
            return reply("400 Bad Request", R"({"error":"时区无效"})");
        }
        return reply("202 Accepted", R"({"success":true})");
    }

    if (strcmp(op->valuestring, "sync") == 0) {
        outlook::RefreshLinked();
        official::RequestSync(true);
        official::RequestSync();
        return reply("202 Accepted", R"({"success":true})");
    }
    if (strcmp(op->valuestring,"event_check") == 0) {
        const auto* key = VoiceString(body.get(),"key");
        const auto* done = cJSON_GetObjectItemCaseSensitive(body.get(),"done");
        int64_t version;
        if (!key || !cJSON_IsBool(done) || !integer("revision",0,UINT32_MAX,version) ||
            !outlook::CheckEvent(key,cJSON_IsTrue(done),version))
            return reply("409 Conflict",R"({"error":"日程已变化或仅供展示，请刷新"})");
        return reply("200 OK",R"({"success":true})");
    }
    if (!strcmp(op->valuestring, "batch") || !strcmp(op->valuestring, "attach_receipt") || !strcmp(op->valuestring, "retry")) {
        using planner::Operation;
        int64_t revision;
        if (!integer("revision", 0, UINT32_MAX, revision)) return reply("400 Bad Request", R"({"error":"清单版本无效"})");
        std::vector<planner::TaskAction> actions;
        bool receipts = false;
        auto parse = [&](const cJSON* item) {
            auto id = [&](const char* field) -> uint32_t {
                const auto* v = cJSON_GetObjectItemCaseSensitive(item, field);
                if (!cJSON_IsNumber(v) || !(v->valuedouble >= 1 && v->valuedouble <= UINT32_MAX) ||
                    floor(v->valuedouble) != v->valuedouble) return 0;
                return static_cast<uint32_t>(v->valuedouble);
            };
            const char* type = VoiceString(item, "op");
            planner::TaskAction a;
            if (!type || !(a.id = id("id"))) return false;
            if (cJSON_HasObjectItem(item, "seen") && !(a.seen = id("seen"))) return false;
            if (!strcmp(type, "check")) {
                auto value = cJSON_GetObjectItemCaseSensitive(item, "done");
                if (!cJSON_IsBool(value)) return false;
                a.done = cJSON_IsTrue(value);
            } else if (!strcmp(type, "remove")) a.op = Operation::Remove;
            else if (!strcmp(type, "retry") || !strcmp(type, "attach_receipt")) {
                a.op = Operation::Retry;
                receipts = true;
                if (!strcmp(type, "attach_receipt") && !(a.copy = id("copy"))) return false;
            } else return false;
            actions.push_back(a);
            return true;
        };
        if (!strcmp(op->valuestring, "batch")) {
            const auto* list = cJSON_GetObjectItemCaseSensitive(body.get(), "items");
            if (!cJSON_IsArray(list) || !list->child || cJSON_GetArraySize(list) > int(planner::kMaxTasks))
                return reply("400 Bad Request", R"({"error":"请选择要处理的事项"})");
            for (auto item = list->child; item; item = item->next)
                if (!parse(item)) return reply("400 Bad Request", R"({"error":"批量操作参数无效"})");
        } else if (!parse(body.get())) return reply("400 Bad Request", R"({"error":"事项或副本无效"})");
        std::unique_lock service(agenda::ServiceLock(), std::defer_lock);
        if (receipts && !service.try_lock()) return reply("423 Locked", R"({"error":"正在与云端核对，稍后自动提交"})");
        uint32_t id;
        const auto result = planner::ApplyTaskBatch(actions, revision, id);
        if (result == planner::Result::Saved) return reply("200 OK", R"({"success":true})");
        if (result == planner::Result::StorageError) return reply("503 Service Unavailable", R"({"error":"设备未能保存，请重试"})");
        const std::string error = "{\"error\":\"所选事项或云端副本已变化，本次操作未保存\",\"id\":" + std::to_string(id) + "}";
        return reply("409 Conflict", error.c_str());
    }
    planner::Operation operation;
    if (strcmp(op->valuestring, "add") == 0) operation = planner::Operation::Add;
    else if (strcmp(op->valuestring, "edit") == 0) operation = planner::Operation::Edit;
    else if (strcmp(op->valuestring, "mirror") == 0) operation = planner::Operation::Mirror;
    else if (strcmp(op->valuestring, "check") == 0) operation = planner::Operation::Check;
    else if (strcmp(op->valuestring, "remove") == 0)
        operation = planner::Operation::Remove;
    else return reply("400 Bad Request", R"({"error":"操作无效"})");

    int64_t revision, id = 0;
    if (!integer("revision", 0, UINT32_MAX, revision) ||
        (operation != planner::Operation::Add && !integer("id", 1, UINT32_MAX, id))) {
        return reply("400 Bad Request", R"({"error":"任务编号或版本无效"})");
    }
    planner::Task task;
    task.id = static_cast<uint32_t>(id);
    if (operation != planner::Operation::Remove && operation != planner::Operation::Retry && operation != planner::Operation::Mirror) {
        const cJSON* done = cJSON_GetObjectItemCaseSensitive(body.get(), "done");
        if (!cJSON_IsBool(done)) return reply("400 Bad Request", R"({"error":"完成状态无效"})");
        task.done = cJSON_IsTrue(done);
    }
    if (operation == planner::Operation::Add || operation == planner::Operation::Edit) {
        int64_t date, minutes;
        const cJSON* title = cJSON_GetObjectItemCaseSensitive(body.get(), "title");
        if (!cJSON_IsString(title) || !integer("date", 0, 99991231, date) ||
            !integer("minutes", -1, 1439, minutes)) {
            return reply("400 Bad Request", R"({"error":"请检查事项、日期及时间"})");
        }
        task.undated = date == 0;
        task.date = task.undated ? 20000101 : static_cast<int>(date);
        task.minutes = static_cast<int>(minutes);
        task.title = title->valuestring;
        if (cJSON_GetObjectItemCaseSensitive(body.get(), "end_date") ||
            cJSON_GetObjectItemCaseSensitive(body.get(), "end_minutes")) {
            int64_t end_date, end_minutes;
            if (!integer("end_date", 0, 99991231, end_date) ||
                !integer("end_minutes", -1, 1439, end_minutes)) {
                return reply("400 Bad Request", R"({"error":"请填写完整的结束日期和时间"})");
            }
            task.end_date = static_cast<int>(end_date);
            task.end_minutes = static_cast<int>(end_minutes);
        } else if (operation == planner::Operation::Edit) {
            // Older clients know only the start. Retain an interval's end
            // unless a client explicitly submits the no-end sentinel.
            std::vector<planner::Task> previous;
            if (!planner::ReadTasks(previous)) return reply("503 Service Unavailable", R"({"error":"无法读取日程"})");
            for (const auto& entry : previous) {
                if (entry.id == task.id) {
                    task.end_date = entry.end_date;
                    task.end_minutes = entry.end_minutes;
                    break;
                }
            }
        }
        const auto *type_field = cJSON_GetObjectItemCaseSensitive(body.get(), "kind");
        const char *kind = VoiceString(body.get(), "kind");
        if (type_field && !kind) return reply("400 Bad Request", R"({"error":"事项类型无效"})");
        std::string route = kind ? kind : "auto";
        bool legacy = false;
        if (operation == planner::Operation::Edit) {
            std::vector<planner::Task> entries;
            if (!planner::ReadSyncRows(entries))
                return reply("503 Service Unavailable", R"({"error":"设备存储读取失败"})");
            for (const auto &entry : entries)
                if (entry.id == task.id) {
                    if (entry.calendar == planner::CalendarLink::Linked && !entry.cal_scope)
                        return reply("409 Conflict",R"({"error":"请在「日历编辑」修改已关联日程"})");
                    legacy = entry.delivery == planner::Delivery::Local && entry.calendar == planner::CalendarLink::None;
                    const char *existing = legacy && entry.kind == planner::ItemKind::Todo ? "local"
                                           : entry.kind == planner::ItemKind::Calendar ? "calendar"
                                                                                       : "todo";
                    if (route != "auto" && route != existing)
                        return reply("400 Bad Request", R"({"error":"已有事项的同步目标不能更改"})");
                    if (agenda::OfficialScope(entry.task_scope) && entry.cloud_id && entry.minutes >= 0 &&
                        task.minutes < 0)
                        return reply("400 Bad Request",
                                     R"({"error":"官方接口不能清除已有提醒时间，可以修改时间或另建一项"})");
                    route = existing;
                    if (legacy) task.kind = entry.kind;
                    break;
                }
        }
        if (!legacy && !planner::RouteNew(task, route))
            return reply(
                "400 Bad Request",
                R"({"error":"请检查起止日期和时间，全天事项只需日期，定时日程需要完整起止"})");

    }
    switch (planner::ChangeTask(operation, task, static_cast<uint32_t>(revision))) {
    case planner::Result::Saved:
        return reply("200 OK", R"({"success":true})");
    case planner::Result::Conflict:
        return reply("409 Conflict", R"({"error":"任务已更改"})");
    case planner::Result::Invalid:
        return reply("400 Bad Request", R"({"error":"事项或日期无效"})");
    case planner::Result::Full:
        return reply("422 Unprocessable Content", R"({"error":"已达 96 项上限"})");
    case planner::Result::Missing:
        return reply("404 Not Found", R"({"error":"待办已删除"})");
    default:
        return reply("503 Service Unavailable", R"({"error":"无法写入设备存储"})");
    }
}

esp_err_t ApTransferServer::UploadHandler(httpd_req_t* req) {
    auto* self = static_cast<ApTransferServer*>(req->user_ctx);
    
    self->NotifyState(kReceivingImage, "Receiving image...");

    char query[96] = {};
    char format[16] = {};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "format", format, sizeof(format));
    }
    const bool is_2bpp = strcmp(format, "bwry2bpp") == 0 || strcmp(format, "2bpp") == 0;
    const size_t expected_size = is_2bpp ? kImage2bppSize : kImage1bppSize;

    if (req->content_len != expected_size) {
        ESP_LOGW(kTag, "Invalid upload size: %u", static_cast<unsigned>(req->content_len));
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "Connection", "close");
        esp_err_t send_ret = httpd_resp_send(req, is_2bpp
            ? "{\"success\":false,\"error\":\"需要400x300 2bpp四色数据\"}"
            : "{\"success\":false,\"error\":\"需要400x300 1bpp数据\"}",
            HTTPD_RESP_USE_STRLEN);
        CloseCurrentSession(req);
        return send_ret == ESP_OK ? ESP_FAIL : send_ret;
    }

    auto* buf = static_cast<uint8_t*>(malloc(expected_size));
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
        return ESP_FAIL;
    }

    // 30 KB normally arrives in well under a second. A client trickling a
    // few bytes per recv timeout would otherwise hold this handler -- and any
    // httpd_stop() waiting for it on the app task -- indefinitely.
    const int64_t receive_deadline_us = esp_timer_get_time() + kUploadDeadlineUs;
    size_t received = 0;
    while (received < expected_size) {
        if (esp_timer_get_time() > receive_deadline_us) {
            free(buf);
            ESP_LOGW(kTag, "Upload timed out after %u/%u bytes",
                     static_cast<unsigned>(received), static_cast<unsigned>(expected_size));
            httpd_resp_send_err(req, HTTPD_408_REQ_TIMEOUT, "Upload timed out");
            return ESP_FAIL;
        }
        int ret = httpd_req_recv(req, reinterpret_cast<char*>(buf + received),
                                 expected_size - received);
        if (ret <= 0) {
            free(buf);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Receive failed");
            return ESP_FAIL;
        }
        received += static_cast<size_t>(ret);
        self->MarkActivity();
    }

    ESP_LOGI(kTag, "Received %u bytes", static_cast<unsigned>(received));
    if (!SessionCookieValid(req)) {
        free(buf);
        return VoiceReply(req,"401 Unauthorized",R"({"error":"管理会话已结束"})");
    }
    self->NotifyState(kProcessingImage, "Processing...");

    PhotoInfo info = {};
    const uint32_t now = static_cast<uint32_t>(time(nullptr));
    const uint64_t ms = static_cast<uint64_t>(esp_timer_get_time() / 1000);
    // Photo storage owns ID allocation. This used to format uptime
    // milliseconds, which restarts near zero on every deep-sleep wake and
    // every reset, so two uploads made at similar uptimes produced the same
    // id -- and photo_save() treats a repeated id as an update, silently
    // replacing the earlier photo's data and metadata.
    if (photo_alloc_id("ap", info.id, sizeof(info.id)) != 0) {
        free(buf);
        ESP_LOGE(kTag, "Could not allocate a photo id for the upload");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "Connection", "close");
        self->NotifyState(kError, "Save failed");
        esp_err_t alloc_ret = httpd_resp_send(
            req, "{\"success\":false,\"error\":\"保存失败\"}", HTTPD_RESP_USE_STRLEN);
        CloseCurrentSession(req);
        return alloc_ret == ESP_OK ? ESP_FAIL : alloc_ret;
    }
    snprintf(info.title, sizeof(info.title), is_2bpp ? "WiFi四色图片" : "WiFi黑白图片");
    snprintf(info.location, sizeof(info.location), "WiFi AP");
    snprintf(info.body, sizeof(info.body), is_2bpp ? "手机 WiFi 传图 · 2 BP 四色" : "手机 WiFi 传图 · 1 BP 黑白");
    info.width = kScreenWidth;
    info.height = kScreenHeight;
    info.file_size = expected_size;
    info.timestamp = now > 0 ? now : static_cast<uint32_t>(ms / 1000);

    if (now > 0) {
        time_t t = now;
        struct tm tm_info;
        localtime_r(&t, &tm_info);
        strftime(info.date, sizeof(info.date), "%Y-%m-%d", &tm_info);
    }

    const bool saved = photo_save(&info, buf) == 0;
    free(buf);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Connection", "close");
    if (saved) {
        self->NotifyState(kImageSaved, info.id);
        if (self->image_received_callback_) {
            self->image_received_callback_(info.id);
        }
        if (self->photos_changed_callback_) {
            self->photos_changed_callback_();
        }
        std::string response = std::string("{\"success\":true,\"id\":\"") + info.id + "\"}";
        esp_err_t send_ret = httpd_resp_send(req, response.c_str(), static_cast<ssize_t>(response.size()));
        if (send_ret != ESP_OK) {
            ESP_LOGW(kTag, "Upload response send failed: %s", esp_err_to_name(send_ret));
            return send_ret;
        }
        CloseCurrentSession(req);
        // Return the device screen to the connection/instructions page after a
        // successful upload. Keeping the renderer in kComplete left the panel
        // showing the saved file id and made the AP flow look stuck before the
        // next upload.
        self->NotifyState(kApStarted, self->GetApIp());
        return ESP_OK;
    }

    self->NotifyState(kError, "Save failed");
    esp_err_t send_ret = httpd_resp_send(req, "{\"success\":false,\"error\":\"保存失败\"}", HTTPD_RESP_USE_STRLEN);
    CloseCurrentSession(req);
    return send_ret == ESP_OK ? ESP_FAIL : send_ret;
}

esp_err_t ApTransferServer::StatusHandler(httpd_req_t* req) {
    auto* self = static_cast<ApTransferServer*>(req->user_ctx);
    const char* mode = "ap";
    const char* ip = kApIp;
    if (self != nullptr) {
        mode = self->mode_ == TransferMode::kLan ? "lan" : "ap";
        ip = self->ap_ip_.empty() ? kApIp : self->ap_ip_.c_str();
    }
    char response[128];
    snprintf(response, sizeof(response),
             "{\"status\":\"ready\",\"mode\":\"%s\",\"ip\":\"%s\",\"url\":\"http://%s/\"}",
             mode, ip, ip);
    SendJson(req, response);
    return ESP_OK;
}

esp_err_t ApTransferServer::SettingsHandler(httpd_req_t* req) {
    auto* self = static_cast<ApTransferServer*>(req->user_ctx);
    // Read-only: the application owns this key. It also owns the slideshow
    // deadline and the settings-page label, and having an HTTP task write the
    // value directly left those three disagreeing until the next boot.
    Settings nvs(kGalleryNamespace, false);
    int interval = nvs.GetInt(kSlideshowIntervalKey, 5);
    bool close_service = false;
    bool stop_wifi = false;
    bool enter_sleep = false;

    if (req->method == HTTP_POST) {
        cJSON* root = ReadJsonBody(req);
        if (!root) {
            SendJson(req, "{\"success\":false,\"error\":\"bad_json\"}");
            return ESP_FAIL;
        }
        cJSON* item = cJSON_GetObjectItemCaseSensitive(root, "slideshow_interval");
        if (cJSON_IsNumber(item)) {
            interval = item->valueint;
            if (interval != 0 && interval != 5 && interval != 10 && interval != 30) {
                interval = 5;
            }
            if (self && self->settings_changed_callback_) {
                self->settings_changed_callback_(interval);
            }
            ESP_LOGI(kTag, "AP settings change requested: slideshow_interval=%d", interval);
        }
        cJSON* service_item = cJSON_GetObjectItemCaseSensitive(root, "service_enabled");
        if (cJSON_IsBool(service_item) && !cJSON_IsTrue(service_item)) {
            close_service = true;
        }
        cJSON* wifi_item = cJSON_GetObjectItemCaseSensitive(root, "wifi_enabled");
        if (cJSON_IsBool(wifi_item) && !cJSON_IsTrue(wifi_item)) {
            stop_wifi = true;
            close_service = true;
        }
        cJSON* sleep_item = cJSON_GetObjectItemCaseSensitive(root, "sleep");
        if (cJSON_IsBool(sleep_item) && cJSON_IsTrue(sleep_item)) {
            close_service = true;
            stop_wifi = true;
            enter_sleep = true;
        }
        cJSON_Delete(root);
    }

    const char* mode = "ap";
    const char* ip = kApIp;
    if (self != nullptr) {
        mode = self->mode_ == TransferMode::kLan ? "lan" : "ap";
        ip = self->ap_ip_.empty() ? kApIp : self->ap_ip_.c_str();
    }
    char response[256];
    snprintf(response, sizeof(response),
             "{\"success\":true,\"slideshow_interval\":%d,\"service_running\":%s,"
             "\"mode\":\"%s\",\"ip\":\"%s\",\"url\":\"http://%s/\","
             "\"closing\":%s,\"sleep\":%s}",
             interval,
             self && self->IsRunning() ? "true" : "false",
             mode,
             ip,
             ip,
             close_service ? "true" : "false",
             enter_sleep ? "true" : "false");
    const esp_err_t sent = SendJson(req, response);
    if (sent == ESP_OK && self && (close_service || stop_wifi || enter_sleep)) {
        ESP_LOGI(kTag, "Web control requested: close_service=%d stop_wifi=%d sleep=%d",
                 close_service ? 1 : 0,
                 stop_wifi ? 1 : 0,
                 enter_sleep ? 1 : 0);
        Application::GetInstance().RequestWebServiceClose(self->SessionId(), stop_wifi, enter_sleep);
    }
    return sent;
}

esp_err_t ApTransferServer::PhotosHandler(httpd_req_t* req) {
    cJSON* root = cJSON_CreateObject();
    cJSON* photos = cJSON_CreateArray();
    if (!root || !photos || !cJSON_AddItemToObject(root, "photos", photos)) {
        if (root) cJSON_Delete(root);
        if (photos) cJSON_Delete(photos);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
        return ESP_FAIL;
    }

    std::vector<PhotoInfo> snapshot(PHOTO_MAX_PHOTOS);
    const int count = photo_list(snapshot.data(), static_cast<int>(snapshot.size()));
    bool ok = count >= 0;
    for (int i = 0; ok && i < count; ++i) {
        const auto& info = snapshot[i];
        cJSON* item = cJSON_CreateObject();
        ok = item && cJSON_AddItemToArray(photos, item);
        if (!ok) { cJSON_Delete(item); break; }
        ok = cJSON_AddStringToObject(item, "id", info.id) &&
             cJSON_AddStringToObject(item, "title", info.title) &&
             cJSON_AddStringToObject(item, "date", info.date) &&
             cJSON_AddStringToObject(item, "location", info.location) &&
             cJSON_AddStringToObject(item, "body", info.body) &&
             cJSON_AddNumberToObject(item, "width", info.width) &&
             cJSON_AddNumberToObject(item, "height", info.height) &&
             cJSON_AddNumberToObject(item, "size", info.file_size) &&
             cJSON_AddStringToObject(item, "format", info.file_size > kImage1bppSize ? "bwry2bpp" : "1bpp");
    }

    char* json = ok ? cJSON_PrintUnformatted(root) : nullptr;
    cJSON_Delete(root);
    if (!json) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Photo list unavailable");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Connection", "close");
    esp_err_t ret = httpd_resp_sendstr(req, json);
    CloseCurrentSession(req);
    cJSON_free(json);
    return ret;
}

esp_err_t ApTransferServer::PhotoHandler(httpd_req_t* req) {
    char query[64] = {};
    char id[16] = {};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "id", id, sizeof(id)) != ESP_OK ||
        id[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing id");
        return ESP_FAIL;
    }

    if (req->method == HTTP_DELETE) {
        const bool deleted = photo_delete(id) == 0;
        auto* self = static_cast<ApTransferServer*>(req->user_ctx);
        if (deleted && self && self->photos_changed_callback_) {
            // Keep the device-side gallery in lockstep with the storage index.
            // Previously DELETE updated SPIFFS only, leaving the renderer with
            // a stale id that the next slideshow tick tried to open.
            self->photos_changed_callback_();
        }
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "Connection", "close");
        esp_err_t ret = httpd_resp_send(req, deleted ? "{\"success\":true}" : "{\"success\":false}",
                                        HTTPD_RESP_USE_STRLEN);
        CloseCurrentSession(req);
        if (ret != ESP_OK) return ret;
        return deleted ? ESP_OK : ESP_FAIL;
    }

    PhotoInfo info = {};
    if (photo_get_by_id(id, &info) != 0 ||
        info.file_size == 0 || info.file_size > kImage2bppSize) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
        return ESP_FAIL;
    }

    auto* buf = static_cast<uint8_t*>(malloc(info.file_size));
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
        return ESP_FAIL;
    }
    const int bytes = photo_load(id, buf, info.file_size);
    if (bytes <= 0) {
        free(buf);
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Connection", "close");
    esp_err_t ret = httpd_resp_send(req, reinterpret_cast<const char*>(buf), bytes);
    CloseCurrentSession(req);
    free(buf);
    return ret;
}

esp_err_t ApTransferServer::PhotoMetaHandler(httpd_req_t* req) {
    cJSON* root = ReadJsonBody(req);
    if (!root) {
        SendJson(req, "{\"success\":false,\"error\":\"bad_json\"}");
        return ESP_FAIL;
    }

    char id[16] = {};
    CopyJsonString(root, "id", id, sizeof(id));
    PhotoInfo info = {};
    if (photo_get_by_id(id, &info) != 0) {
        cJSON_Delete(root);
        SendJson(req, "{\"success\":false,\"error\":\"not_found\"}");
        return ESP_FAIL;
    }

    CopyJsonString(root, "title", info.title, sizeof(info.title));
    CopyJsonString(root, "date", info.date, sizeof(info.date));
    CopyJsonString(root, "location", info.location, sizeof(info.location));
    CopyJsonString(root, "body", info.body, sizeof(info.body));
    cJSON_Delete(root);

    auto* self = static_cast<ApTransferServer*>(req->user_ctx);
    const bool ok = photo_update_info(id, &info) == 0;
    if (ok && self && self->photos_changed_callback_) {
        self->photos_changed_callback_();
    }
    SendJson(req, ok ? "{\"success\":true}" : "{\"success\":false}");
    return ok ? ESP_OK : ESP_FAIL;
}

esp_err_t ApTransferServer::PhotoLayoutHandler(httpd_req_t* req) {
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> body(ReadJsonBody(req, 4096, true), cJSON_Delete);
    auto read_ids = [&](const char* name, std::vector<std::string>& ids) {
        const auto* list = cJSON_GetObjectItemCaseSensitive(body.get(), name);
        if (!cJSON_IsArray(list) || cJSON_GetArraySize(list) > PHOTO_MAX_PHOTOS) return false;
        for (const auto* item = list->child; item; item = item->next) {
            if (!cJSON_IsString(item) || strlen(item->valuestring) >= sizeof(PhotoInfo::id)) return false;
            ids.emplace_back(item->valuestring);
        }
        return true;
    };
    std::vector<std::string> base, keep;
    auto result = read_ids("base", base) && read_ids("keep", keep)
        ? photo_apply_layout(base, keep) : PhotoEditResult::Invalid;
    if (result == PhotoEditResult::Conflict)
        return VoiceReply(req, "409 Conflict", R"({"success":false,"error":"album_changed"})");
    if (result == PhotoEditResult::Invalid)
        return VoiceReply(req, "400 Bad Request", R"({"success":false,"error":"invalid_layout"})");
    if (result != PhotoEditResult::Saved)
        return VoiceReply(req, "503 Service Unavailable", R"({"success":false,"error":"storage"})");
    auto* self = static_cast<ApTransferServer*>(req->user_ctx);
    if (self && self->photos_changed_callback_) self->photos_changed_callback_();
    return VoiceReply(req, "200 OK", R"({"success":true})");
}

esp_err_t ApTransferServer::PhotoMoveHandler(httpd_req_t* req) {
    cJSON* root = ReadJsonBody(req);
    if (!root) {
        SendJson(req, "{\"success\":false,\"error\":\"bad_json\"}");
        return ESP_FAIL;
    }
    char id[16] = {};
    CopyJsonString(root, "id", id, sizeof(id));
    cJSON* delta_item = cJSON_GetObjectItemCaseSensitive(root, "delta");
    const int delta = cJSON_IsNumber(delta_item) ? delta_item->valueint : 0;
    cJSON_Delete(root);

    auto* self = static_cast<ApTransferServer*>(req->user_ctx);
    const bool ok = photo_move(id, delta) == 0;
    if (ok && self && self->photos_changed_callback_) {
        self->photos_changed_callback_();
    }
    SendJson(req, ok ? "{\"success\":true}" : "{\"success\":false}");
    return ok ? ESP_OK : ESP_FAIL;
}

esp_err_t ApTransferServer::PhotoShowHandler(httpd_req_t* req) {
    cJSON* root = ReadJsonBody(req);
    if (!root) {
        SendJson(req, "{\"success\":false,\"error\":\"bad_json\"}");
        return ESP_FAIL;
    }
    char id[16] = {};
    CopyJsonString(root, "id", id, sizeof(id));
    cJSON_Delete(root);

    auto* self = static_cast<ApTransferServer*>(req->user_ctx);
    const bool ok = self && self->show_photo_callback_ && self->show_photo_callback_(id);
    SendJson(req, ok ? "{\"success\":true}" : "{\"success\":false,\"error\":\"not_found\"}");
    return ok ? ESP_OK : ESP_FAIL;
}

void ApTransferServer::NotifyState(ServerState state, const std::string& message) {
    ESP_LOGI(kTag, "State: %d, message: %s", state, message.c_str());
    if (state_callback_) {
        state_callback_(state, message);
    }
}

void ApTransferServer::SetStateCallback(std::function<void(ServerState, const std::string&)> callback) {
    state_callback_ = callback;
}

void ApTransferServer::SetImageReceivedCallback(std::function<void(const char* photo_id)> callback) {
    image_received_callback_ = callback;
}

void ApTransferServer::SetSettingsChangedCallback(std::function<void(int)> callback) {
    settings_changed_callback_ = callback;
}

void ApTransferServer::SetPhotosChangedCallback(std::function<void()> callback) {
    photos_changed_callback_ = callback;
}

void ApTransferServer::SetShowPhotoCallback(std::function<bool(const std::string&)> callback) {
    show_photo_callback_ = std::move(callback);
}

}  // namespace rawdraw
