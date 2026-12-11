#include "wifi_configuration_ap.h"
#include <cinttypes>
#include <cstdio>
#include <new>
#include <memory>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <esp_err.h>
#include <esp_event.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <lwip/ip_addr.h>
#include <lwip/sockets.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <cJSON.h>
#if !CONFIG_IDF_TARGET_ESP32P4
#include <esp_smartconfig.h>
#endif
#include "gzip_page.h"
#include "ssid_manager.h"
#include "wifi_credentials.h"
#include "wifi_request_body.h"
#include "sdkconfig.h"
#include <esp_check.h>

#define TAG "WifiConfigurationAp"

#define WIFI_GOT_IP_BIT BIT0
#define WIFI_FAIL_BIT   BIT1

// Lets the /submit reply leave before the station scan takes the radio off
// the hotspot's channel.
constexpr uint32_t kProvisionStartDelayMs = 300;
// Leaves the portal once credentials are saved even if the page never comes
// back for the result (a phone that dropped off at the channel switch).
constexpr uint32_t kProvisionFallbackExitMs = 15000;

GZIP_PAGE_DECLARE(wifi_configuration);
GZIP_PAGE_DECLARE(wifi_configuration_done);

static int PortalBody(httpd_req_t* req, char* dst, size_t size) {
    const auto until = esp_timer_get_time() + 15000000;
    return ReadWifiRequestBody(dst, size, [req,until](char* out, size_t n) {
        return esp_timer_get_time() >= until ? HTTPD_SOCK_ERR_TIMEOUT : httpd_req_recv(req,out,n);
    });
}

static bool PortalHost(httpd_req_t* req) {
    char host[24]{};
    return httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host))==ESP_OK &&
           (!strcmp(host,"192.168.4.1") || !strcmp(host,"192.168.4.1:80"));
}

static bool ProvisioningWrite(httpd_req_t* req) {
    char value[3]{};
    if (PortalHost(req) && httpd_req_get_hdr_value_str(req,"X-Note4C-UI",value,sizeof(value)) == ESP_OK && !strcmp(value,"1")) return true;
    httpd_resp_send_err(req,HTTPD_403_FORBIDDEN,"Open the Wi-Fi setup page on the device hotspot");
    return false;
}

WifiConfigurationAp::WifiConfigurationAp()
{
    event_group_ = xEventGroupCreate();
    language_ = "zh-CN";
    sleep_mode_ = false;
    instance_any_id_ = nullptr;
    instance_got_ip_ = nullptr;
    max_tx_power_ = 0;
    remember_bssid_ = false;
}

std::vector<wifi_ap_record_t> WifiConfigurationAp::GetAccessPoints()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return ap_records_;
}   

WifiConfigurationAp::~WifiConfigurationAp()
{
    Stop();
    if (event_group_) {
        vEventGroupDelete(event_group_);
        event_group_ = nullptr;
    }
}

void WifiConfigurationAp::SetLanguage(const std::string &&language)
{
    language_ = language;
}

void WifiConfigurationAp::SetLanguage(const std::string &language)
{
    language_ = language;
}

void WifiConfigurationAp::SetSsidPrefix(const std::string &&ssid_prefix)
{
    ssid_prefix_ = ssid_prefix;
}

void WifiConfigurationAp::SetSsidPrefix(const std::string &ssid_prefix)
{
    ssid_prefix_ = ssid_prefix;
}

void WifiConfigurationAp::SetPassword(const std::string &&password)
{
    password_ = password;
}

void WifiConfigurationAp::SetPassword(const std::string &password)
{
    password_ = password;
}

esp_err_t WifiConfigurationAp::Start()
{
    if (!event_group_) return ESP_ERR_NO_MEM;
    stopping_ = false;
    {
        std::lock_guard<std::mutex> lock(provision_mutex_);
        provision_.Begin();
    }
    // Register event handlers
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT,
                                                        ESP_EVENT_ANY_ID,
                                                        &WifiConfigurationAp::WifiEventHandler,
                                                        this,
                                                        &instance_any_id_), TAG, "Wi-Fi event registration failed");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT,
                                                        IP_EVENT_STA_GOT_IP,
                                                        &WifiConfigurationAp::IpEventHandler,
                                                        this,
                                                        &instance_got_ip_), TAG, "Wi-Fi event registration failed");

    ESP_RETURN_ON_ERROR(StartAccessPoint(), TAG, "Hotspot start failed");
    ESP_RETURN_ON_ERROR(StartWebServer(), TAG, "Portal start failed");
    

    // Setup periodic WiFi scan timer
    esp_timer_create_args_t timer_args = {
        .callback = [](void* arg) {
            auto* self = static_cast<WifiConfigurationAp*>(arg);
            if (!self->stopping_ && !self->is_connecting_) {
                esp_wifi_scan_start(nullptr, false);
            }
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wifi_scan_timer",
        .skip_unhandled_events = true
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer_args, &scan_timer_), TAG, "Scan timer creation failed");
    esp_wifi_scan_start(nullptr, false);
    return esp_timer_start_periodic(scan_timer_, 10 * 1000000);
}

std::string WifiConfigurationAp::GetSsid()
{
    // Get MAC and use it to generate a unique SSID
    uint8_t mac[6];
#if CONFIG_IDF_TARGET_ESP32P4
    esp_wifi_get_mac(WIFI_IF_AP, mac);
#else
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP));
#endif
    char ssid[32];
    snprintf(ssid, sizeof(ssid), "%s-%02X%02X", ssid_prefix_.c_str(), mac[4], mac[5]);
    return std::string(ssid);
}

std::string WifiConfigurationAp::GetWebServerUrl()
{
    // http://192.168.4.1
    return "http://192.168.4.1";
}

std::string WifiConfigurationAp::GetPassword() const
{
    return password_;
}

esp_err_t WifiConfigurationAp::StartAccessPoint()
{
    // Note: esp_netif_init() and esp_wifi_init() should be called once before calling this method
    // WiFi driver is initialized by WifiManager::Initialize() and kept alive
    
    // Create the default WiFi AP interface
    ap_netif_ = esp_netif_create_default_wifi_ap();
    // The portal runs in APSTA mode and tests submitted credentials on the
    // station side, which needs a station interface for DHCP. WifiStation
    // destroys its own when it stops, so without this IP_EVENT_STA_GOT_IP
    // never fired, every test connection timed out and /submit never saved.
    // Never create a second one: the default key is unique and a duplicate
    // aborts in esp_netif_new().
    if (esp_netif_get_handle_from_ifkey("WIFI_STA_DEF") == nullptr) {
        sta_netif_ = esp_netif_create_default_wifi_sta();
    }

    // Set the router IP address to 192.168.4.1
    esp_netif_ip_info_t ip_info;
    IP4_ADDR(&ip_info.ip, 192, 168, 4, 1);
    IP4_ADDR(&ip_info.gw, 192, 168, 4, 1);
    IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);
    esp_netif_dhcps_stop(ap_netif_);
    esp_netif_set_ip_info(ap_netif_, &ip_info);
    esp_netif_dhcps_start(ap_netif_);

    // Start the DNS server
    dns_server_ = std::make_unique<DnsServer>();
    dns_server_->Start(ip_info.gw);

    // Get the SSID
    std::string ssid = GetSsid();

    // Set the WiFi configuration
    wifi_config_t wifi_config = {};
    strcpy((char *)wifi_config.ap.ssid, ssid.c_str());
    wifi_config.ap.ssid_len = ssid.length();
    wifi_config.ap.max_connection = 4;
    if (password_.length() >= 8) {
        strlcpy((char *)wifi_config.ap.password, password_.c_str(), sizeof(wifi_config.ap.password));
        wifi_config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        wifi_config.ap.authmode = WIFI_AUTH_OPEN;
    }

    // Start the WiFi Access Point
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_APSTA), TAG, "Wi-Fi setup failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &wifi_config), TAG, "Wi-Fi setup failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_NONE), TAG, "Wi-Fi setup failed");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Wi-Fi setup failed");

#ifdef CONFIG_SOC_WIFI_SUPPORT_5G
    ESP_RETURN_ON_ERROR(esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO), TAG, "Wi-Fi setup failed");
#else
    ESP_RETURN_ON_ERROR(esp_wifi_set_band_mode(WIFI_BAND_MODE_2G_ONLY), TAG, "Wi-Fi setup failed");
#endif

    ESP_LOGI(TAG, "Access Point started with SSID %s auth=%s", ssid.c_str(),
             wifi_config.ap.authmode == WIFI_AUTH_OPEN ? "open" : "wpa2");

    // 加载高级配置
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("wifi", NVS_READONLY, &nvs);
    if (err == ESP_OK) {
        // 读取OTA URL
        char ota_url[256] = {0};
        size_t ota_url_size = sizeof(ota_url);
        err = nvs_get_str(nvs, "ota_url", ota_url, &ota_url_size);
        if (err == ESP_OK) {
            ota_url_ = ota_url;
        }

        // 读取WiFi功率
        err = nvs_get_i8(nvs, "max_tx_power", &max_tx_power_);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "WiFi max tx power from NVS: %d", max_tx_power_);
            if (esp_wifi_set_max_tx_power(max_tx_power_) != ESP_OK) {
                esp_wifi_get_max_tx_power(&max_tx_power_);
            }
        } else {
            esp_wifi_get_max_tx_power(&max_tx_power_);
        }

        // 读取BSSID记忆设置
        uint8_t remember_bssid = 0;
        err = nvs_get_u8(nvs, "remember_bssid", &remember_bssid);
        if (err == ESP_OK) {
            remember_bssid_ = remember_bssid != 0;
        } else {
            remember_bssid_ = false; // 默认值
        }

        // 读取睡眠模式设置
        uint8_t sleep_mode = 0;
        err = nvs_get_u8(nvs, "sleep_mode", &sleep_mode);
        if (err == ESP_OK) {
            sleep_mode_ = sleep_mode != 0;
        } else {
            sleep_mode_ = true; // 默认值
        }

        nvs_close(nvs);
    }
    return ESP_OK;
}

esp_err_t WifiConfigurationAp::StartWebServer()
{
    // Start the web server
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 24;
    config.stack_size = 8192; // Provisioning writes and Wi-Fi connection callbacks share this task.
    config.uri_match_fn = httpd_uri_match_wildcard;
    // 5G Network takes longer to connect
    config.recv_wait_timeout = 15;
    config.send_wait_timeout = 15;
    // During a station connection test the server is also listening on the
    // station socket. Provisioning belongs exclusively to the device hotspot.
    config.open_fn = [](httpd_handle_t, int fd) -> esp_err_t {
        sockaddr_storage local{};
        socklen_t size = sizeof(local);
        if (getsockname(fd,reinterpret_cast<sockaddr*>(&local),&size)!=0) return ESP_FAIL;
        const auto ap = inet_addr("192.168.4.1");
        if (local.ss_family==AF_INET)
            return reinterpret_cast<const sockaddr_in*>(&local)->sin_addr.s_addr==ap ? ESP_OK : ESP_FAIL;
#if CONFIG_LWIP_IPV6
        if (local.ss_family==AF_INET6) {
            const auto& addr = reinterpret_cast<const sockaddr_in6*>(&local)->sin6_addr;
            constexpr uint8_t mapped[12]{0,0,0,0,0,0,0,0,0,0,0xff,0xff};
            if (!memcmp(&addr,mapped,sizeof(mapped)) &&
                !memcmp(reinterpret_cast<const uint8_t*>(&addr)+12,&ap,sizeof(ap))) return ESP_OK;
        }
#endif
        return ESP_FAIL;
    };
    ESP_RETURN_ON_ERROR(httpd_start(&server_, &config), TAG, "Portal listener unavailable");

    // Register the index.html file
    httpd_uri_t index_html = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = [](httpd_req_t *req) -> esp_err_t {
            httpd_resp_set_hdr(req, "Connection", "close");
            if (!PortalHost(req)) {
                httpd_resp_set_status(req,"302 Found");
                httpd_resp_set_hdr(req,"Location","http://192.168.4.1/");
                return httpd_resp_sendstr(req,"");
            }
            httpd_resp_set_hdr(req,"X-Frame-Options","DENY");
            httpd_resp_set_hdr(req,"Cache-Control","no-store");
            gzip_page::Send(req, GZIP_PAGE(wifi_configuration));
            return ESP_OK;
        },
        .user_ctx = NULL
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &index_html), TAG, "Portal route registration failed");

    // Register the /saved/list URI
    httpd_uri_t saved_list = {
        .uri = "/saved/list",
        .method = HTTP_GET,
        .handler = [](httpd_req_t *req) -> esp_err_t {
            auto ssid_list = SsidManager::GetInstance().GetSsidList();
            cJSON* list = cJSON_CreateArray();
            for (const auto& ssid : ssid_list) {
                cJSON_AddItemToArray(list, cJSON_CreateString(ssid.ssid.c_str()));
            }
            char* json_str = cJSON_PrintUnformatted(list);
            cJSON_Delete(list);
            if (!json_str) {
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
                return ESP_FAIL;
            }
            httpd_resp_set_type(req, "application/json");
            httpd_resp_set_hdr(req, "Connection", "close");
            httpd_resp_send(req, json_str, HTTPD_RESP_USE_STRLEN);
            cJSON_free(json_str);
            return ESP_OK;
        },
        .user_ctx = NULL
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &saved_list), TAG, "Portal route registration failed");

    auto update_saved = [](httpd_req_t* req) -> esp_err_t {
        if (!ProvisioningWrite(req)) return ESP_FAIL;
        char ssid[33];
        const auto length = req->content_len;
        if (!length || length >= sizeof(ssid) || PortalBody(req,ssid,length) != 0 ||
            memchr(ssid, 0, length)) {
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid network name");
        }
        auto& manager = SsidManager::GetInstance();
        const bool ok = strcmp(req->uri, "/saved/delete")==0 ? manager.RemoveSsid(ssid) : manager.SetDefaultSsid(ssid);
        if (!ok) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Network list not saved");
        httpd_resp_set_type(req,"application/json");
        return httpd_resp_sendstr(req,"{}");
    };
    httpd_uri_t saved_set_default = {.uri="/saved/set_default",.method=HTTP_POST,.handler=update_saved,.user_ctx=nullptr};
    httpd_uri_t saved_delete = {.uri="/saved/delete",.method=HTTP_POST,.handler=update_saved,.user_ctx=nullptr};
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &saved_set_default), TAG, "Portal route registration failed");
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &saved_delete), TAG, "Portal route registration failed");

    // Register the /scan URI
    httpd_uri_t scan = {
        .uri = "/scan",
        .method = HTTP_GET,
        .handler = [](httpd_req_t *req) -> esp_err_t {
            auto *this_ = static_cast<WifiConfigurationAp *>(req->user_ctx);
            std::lock_guard<std::mutex> lock(this_->mutex_);

            // Check if 5G is supported
            bool support_5g = false;
#ifdef CONFIG_SOC_WIFI_SUPPORT_5G
            support_5g = true;
#endif

            // Send the scan results as JSON
            httpd_resp_set_type(req, "application/json");
            httpd_resp_set_hdr(req, "Connection", "close");
            httpd_resp_sendstr_chunk(req, "{\"support_5g\":");
            httpd_resp_sendstr_chunk(req, support_5g ? "true" : "false");
            httpd_resp_sendstr_chunk(req, ",\"aps\":[");
            for (int i = 0; i < this_->ap_records_.size(); i++) {
                ESP_LOGI(TAG, "SSID: %s, RSSI: %d, Authmode: %d",
                    (char *)this_->ap_records_[i].ssid, this_->ap_records_[i].rssi, this_->ap_records_[i].authmode);
                cJSON* record = cJSON_CreateObject();
                cJSON_AddStringToObject(record, "ssid", (char*)this_->ap_records_[i].ssid);
                cJSON_AddNumberToObject(record, "rssi", this_->ap_records_[i].rssi);
                cJSON_AddNumberToObject(record, "authmode", this_->ap_records_[i].authmode);
                char* buf = cJSON_PrintUnformatted(record);
                cJSON_Delete(record);
                if (!buf) return ESP_FAIL;
                httpd_resp_sendstr_chunk(req, buf);
                cJSON_free(buf);
                if (i < this_->ap_records_.size() - 1) {
                    httpd_resp_sendstr_chunk(req, ",");
                }
            }
            httpd_resp_sendstr_chunk(req, "]}");
            httpd_resp_sendstr_chunk(req, NULL);
            return ESP_OK;
        },
        .user_ctx = this
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &scan), TAG, "Portal route registration failed");

    // Register the form submission
    httpd_uri_t form_submit = {
        .uri = "/submit",
        .method = HTTP_POST,
        .handler = [](httpd_req_t *req) -> esp_err_t {
            if (!ProvisioningWrite(req)) return ESP_FAIL;
            char *buf;
            size_t buf_len = req->content_len;
            if (buf_len == 0 || buf_len > 1024) { // 限制最大请求体大小
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Payload too large");
                return ESP_FAIL;
            }

            buf = (char *)malloc(buf_len + 1);
            if (!buf) {
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to allocate memory");
                return ESP_FAIL;
            }

            int receive_result = PortalBody(req,buf,buf_len);
            if (receive_result != 0) {
                free(buf);
                if (receive_result == HTTPD_SOCK_ERR_TIMEOUT) {
                    httpd_resp_send_408(req);
                } else {
                    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Failed to receive request");
                }
                return ESP_FAIL;
            }

            // 解析 JSON 数据
            cJSON *json = memchr(buf,0,buf_len) ? nullptr : cJSON_ParseWithLengthOpts(buf,buf_len+1,nullptr,true);
            free(buf);
            if (!json) {
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
                return ESP_FAIL;
            }

            cJSON *ssid_item = cJSON_GetObjectItemCaseSensitive(json, "ssid");
            cJSON *password_item = cJSON_GetObjectItemCaseSensitive(json, "password");

            if (!cJSON_IsString(ssid_item) || (ssid_item->valuestring == NULL) || (strlen(ssid_item->valuestring) >= 33)) {
                cJSON_Delete(json);
                httpd_resp_send(req, "{\"success\":false,\"error\":\"Invalid SSID\"}", HTTPD_RESP_USE_STRLEN);
                return ESP_OK;
            }

            std::string ssid_str = ssid_item->valuestring;
            std::string password_str = "";
            if (password_item && !cJSON_IsString(password_item)) {
                cJSON_Delete(json);
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid password type");
                return ESP_OK;
            }
            if (cJSON_IsString(password_item) && password_item->valuestring) {
                password_str = password_item->valuestring;
            }
            if (!wifi_credentials::Valid(ssid_str, password_str)) {
                cJSON_Delete(json);
                httpd_resp_set_type(req, "application/json");
                httpd_resp_sendstr(req, "{\"success\":false,\"error\":\"SSID must be 1-32 bytes; password must be empty, 8-63 bytes, or 64 hexadecimal digits\"}");
                return ESP_OK;
            }

            cJSON_Delete(json);
            // Answer before testing: joining a router on another channel moves
            // the hotspot, and a reply held across that switch was lost. The
            // page polls /provision_status for the result.
            auto *this_ = static_cast<WifiConfigurationAp *>(req->user_ctx);
            uint32_t attempt = 0;
            uint32_t session = 0;
            provisioning::Submit result;
            {
                std::lock_guard<std::mutex> lock(this_->provision_mutex_);
                result = this_->provision_.Start(&attempt);
                session = this_->provision_.session();
            }
            httpd_resp_set_type(req, "application/json");
            httpd_resp_set_hdr(req, "Cache-Control", "no-store");
            httpd_resp_set_hdr(req, "Connection", "close");
            if (result == provisioning::Submit::Busy) {
                return httpd_resp_sendstr(req, "{\"success\":false,\"reason\":\"busy\",\"error\":\"A connection attempt is already running\"}");
            }
            if (result == provisioning::Submit::Done) {
                return httpd_resp_sendstr(req, "{\"success\":false,\"reason\":\"done\",\"error\":\"Wi-Fi is already configured\"}");
            }
            char reply[64];
            snprintf(reply, sizeof(reply), "{\"success\":true,\"accepted\":true,\"attempt\":%" PRIu32 "}", attempt);
            const esp_err_t sent = httpd_resp_sendstr(req, reply);
            // Even if the reply was lost the page finds this attempt by polling.
            this_->StartProvisionWorker(session, attempt, std::move(ssid_str), std::move(password_str));
            return sent;
        },
        .user_ctx = this
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &form_submit), TAG, "Portal route registration failed");

    // Register the done.html page
    httpd_uri_t done_html = {
        .uri = "/done.html",
        .method = HTTP_GET,
        .handler = [](httpd_req_t *req) -> esp_err_t {
            auto* this_ = static_cast<WifiConfigurationAp*>(req->user_ctx);
            httpd_resp_set_hdr(req, "Connection", "close");
            gzip_page::Send(req, GZIP_PAGE(wifi_configuration_done));
            // The page's own POST /exit crosses the same channel switch and
            // was often lost; fetching the page is enough once credentials are
            // saved (TakeExit refuses before that).
            this_->RequestExit(provisioning::ExitReason::DonePage, this_->CurrentSession());
            return ESP_OK;
        },
        .user_ctx = this
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &done_html), TAG, "Portal route registration failed");

    // Register the exit endpoint - exits config mode without rebooting
    httpd_uri_t exit_config = {
        .uri = "/exit",
        .method = HTTP_POST,
        .handler = [](httpd_req_t *req) -> esp_err_t {
            if (!ProvisioningWrite(req)) return ESP_FAIL;
            auto* this_ = static_cast<WifiConfigurationAp*>(req->user_ctx);
            
            // 设置响应头，防止浏览器缓存
            httpd_resp_set_type(req, "application/json");
            httpd_resp_set_hdr(req, "Cache-Control", "no-store");
            httpd_resp_set_hdr(req, "Connection", "close");
            // 发送响应
            httpd_resp_send(req, "{\"success\":true}", HTTPD_RESP_USE_STRLEN);
            this_->RequestExit(provisioning::ExitReason::Requested, this_->CurrentSession());
            return ESP_OK;
        },
        .user_ctx = this
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &exit_config), TAG, "Portal route registration failed");

    httpd_uri_t provision_status = {
        .uri = "/provision_status",
        .method = HTTP_GET,
        .handler = [](httpd_req_t *req) -> esp_err_t {
            auto* this_ = static_cast<WifiConfigurationAp*>(req->user_ctx);
            uint32_t attempt = 0;
            provisioning::Phase phase;
            provisioning::Failure failure;
            {
                std::lock_guard<std::mutex> lock(this_->provision_mutex_);
                attempt = this_->provision_.attempt();
                phase = this_->provision_.phase();
                failure = this_->provision_.failure();
            }
            char reply[96];
            snprintf(reply, sizeof(reply), "{\"attempt\":%" PRIu32 ",\"state\":\"%s\",\"reason\":\"%s\"}",
                     attempt, provisioning::PhaseName(phase), provisioning::FailureName(failure));
            httpd_resp_set_type(req, "application/json");
            httpd_resp_set_hdr(req, "Cache-Control", "no-store");
            httpd_resp_set_hdr(req, "Connection", "close");
            return httpd_resp_sendstr(req, reply);
        },
        .user_ctx = this
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &provision_status), TAG, "Portal route registration failed");

    auto captive_portal_handler = [](httpd_req_t *req) -> esp_err_t {
        auto *this_ = static_cast<WifiConfigurationAp *>(req->user_ctx);
        std::string url = this_->GetWebServerUrl() + "/?lang=" + this_->language_ + "&_=" + std::to_string(esp_timer_get_time());
        // Set content type to prevent browser warnings
        httpd_resp_set_type(req, "text/html");
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", url.c_str());
        httpd_resp_set_hdr(req, "Connection", "close");
        httpd_resp_send(req, NULL, 0);
        return ESP_OK;
    };

    // Register all common captive portal detection endpoints
    const char* captive_portal_urls[] = {
        "/hotspot-detect.html",    // Apple
        "/generate_204*",           // Android
        "/mobile/status.php",      // Android
        "/check_network_status.txt", // Windows
        "/ncsi.txt",              // Windows
        "/fwlink/",               // Microsoft
        "/connectivity-check.html", // Firefox
        "/success.txt",           // Various
        "/portal.html",           // Various
        "/library/test/success.html" // Apple
    };

    for (const auto& url : captive_portal_urls) {
        httpd_uri_t redirect_uri = {
            .uri = url,
            .method = HTTP_GET,
            .handler = captive_portal_handler,
            .user_ctx = this
        };
        ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &redirect_uri), TAG, "Portal route registration failed");
    }

    // Register the /advanced/config URI
    httpd_uri_t advanced_config = {
        .uri = "/advanced/config",
        .method = HTTP_GET,
        .handler = [](httpd_req_t *req) -> esp_err_t {
            // 获取当前对象
            auto *this_ = static_cast<WifiConfigurationAp *>(req->user_ctx);
            
            // 创建JSON对象
            cJSON *json = cJSON_CreateObject();
            if (!json) {
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create JSON");
                return ESP_FAIL;
            }

            // 添加配置项到JSON
            if (!this_->ota_url_.empty()) {
                cJSON_AddStringToObject(json, "ota_url", this_->ota_url_.c_str());
            }
            cJSON_AddNumberToObject(json, "max_tx_power", this_->max_tx_power_);
            cJSON_AddBoolToObject(json, "remember_bssid", this_->remember_bssid_);
            cJSON_AddBoolToObject(json, "sleep_mode", this_->sleep_mode_);

            // 发送JSON响应
            char *json_str = cJSON_PrintUnformatted(json);
            cJSON_Delete(json);
            if (!json_str) {
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to print JSON");
                return ESP_FAIL;
            }

            httpd_resp_set_type(req, "application/json");
            httpd_resp_set_hdr(req, "Connection", "close");
            httpd_resp_send(req, json_str, strlen(json_str));
            free(json_str);
            return ESP_OK;
        },
        .user_ctx = this
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &advanced_config), TAG, "Portal route registration failed");

    // Register the /advanced/submit URI
    httpd_uri_t advanced_submit = {
        .uri = "/advanced/submit",
        .method = HTTP_POST,
        .handler = [](httpd_req_t *req) -> esp_err_t {
            if (!ProvisioningWrite(req)) return ESP_FAIL;
            char *buf;
            size_t buf_len = req->content_len;
            if (buf_len > 1024) {
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Payload too large");
                return ESP_FAIL;
            }

            buf = (char *)malloc(buf_len + 1);
            if (!buf) {
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to allocate memory");
                return ESP_FAIL;
            }

            int ret = PortalBody(req,buf,buf_len);
            if (ret != 0) {
                free(buf);
                if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                    httpd_resp_send_408(req);
                } else {
                    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Failed to receive request");
                }
                return ESP_FAIL;
            }

            // 解析JSON数据
            cJSON *json = memchr(buf,0,buf_len) ? nullptr : cJSON_ParseWithLengthOpts(buf,buf_len+1,nullptr,true);
            free(buf);
            if (!json) {
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
                return ESP_FAIL;
            }

            // 获取当前对象
            auto *this_ = static_cast<WifiConfigurationAp *>(req->user_ctx);

            // 打开NVS
            nvs_handle_t nvs;
            esp_err_t err = nvs_open("wifi", NVS_READWRITE, &nvs);
            if (err != ESP_OK) {
                cJSON_Delete(json);
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to open NVS");
                return ESP_FAIL;
            }

            const auto* ota = cJSON_GetObjectItemCaseSensitive(json, "ota_url");
            const auto* power = cJSON_GetObjectItemCaseSensitive(json, "max_tx_power");
            const auto* remember = cJSON_GetObjectItemCaseSensitive(json, "remember_bssid");
            const auto* sleep = cJSON_GetObjectItemCaseSensitive(json, "sleep_mode");
            const bool valid = cJSON_IsObject(json) &&
                (!ota || (cJSON_IsString(ota) && strlen(ota->valuestring) < 256)) &&
                (!power || (cJSON_IsNumber(power) && power->valuedouble == power->valueint &&
                            power->valueint >= 8 && power->valueint <= 84)) &&
                (!remember || cJSON_IsBool(remember)) && (!sleep || cJSON_IsBool(sleep));
            if (!valid) {
                nvs_close(nvs);
                cJSON_Delete(json);
                return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi settings");
            }
            if (power) err = esp_wifi_set_max_tx_power(power->valueint);
            if (err == ESP_OK && ota) err = nvs_set_str(nvs, "ota_url", ota->valuestring);
            if (err == ESP_OK && power) err = nvs_set_i8(nvs, "max_tx_power", power->valueint);
            if (err == ESP_OK && remember) err = nvs_set_u8(nvs, "remember_bssid", cJSON_IsTrue(remember));
            if (err == ESP_OK && sleep) err = nvs_set_u8(nvs, "sleep_mode", cJSON_IsTrue(sleep));
            if (err == ESP_OK) err = nvs_commit(nvs);
            nvs_close(nvs);
            if (err == ESP_OK) {
                if (ota) this_->ota_url_ = ota->valuestring;
                if (power) this_->max_tx_power_ = power->valueint;
                if (remember) this_->remember_bssid_ = cJSON_IsTrue(remember);
                if (sleep) this_->sleep_mode_ = cJSON_IsTrue(sleep);
            } else if (power) {
                esp_wifi_set_max_tx_power(this_->max_tx_power_);
            }
            cJSON_Delete(json);
            if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to save configuration");
            httpd_resp_set_type(req, "application/json");
            httpd_resp_set_hdr(req, "Connection", "close");
            httpd_resp_send(req, "{\"success\":true}", HTTPD_RESP_USE_STRLEN);

            return ESP_OK;
        },
        .user_ctx = this
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(server_, &advanced_submit), TAG, "Portal route registration failed");

    ESP_LOGI(TAG, "Web server started");
    return ESP_OK;
}

bool WifiConfigurationAp::ConnectToWifi(const std::string &ssid, const std::string &password)
{
    if (!wifi_credentials::Valid(ssid, password)) {
        ESP_LOGE(TAG, "Invalid WiFi credential length or PSK format");
        return false;
    }
    
    is_connecting_ = true;
    esp_wifi_scan_stop();
    xEventGroupClearBits(event_group_, WIFI_GOT_IP_BIT | WIFI_FAIL_BIT);
    if (stopping_) {
        is_connecting_ = false;
        return false;
    }

    wifi_config_t wifi_config;
    bzero(&wifi_config, sizeof(wifi_config));
    wifi_credentials::Assign(wifi_config.sta, ssid, password);
    wifi_config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wifi_config.sta.failure_retry_cnt = 1;
    
    auto ret = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (ret == ESP_OK) ret = esp_wifi_connect();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to connect to WiFi: %d", ret);
        esp_wifi_disconnect();
        is_connecting_ = false;
        return false;
    }
    ESP_LOGI(TAG, "Connecting to WiFi %s", ssid.c_str());

    // Allow authentication and slower DHCP servers time to complete.
    EventBits_t bits = xEventGroupWaitBits(
        event_group_,
        WIFI_GOT_IP_BIT | WIFI_FAIL_BIT,
        pdTRUE,
        pdFALSE,
        pdMS_TO_TICKS(30000)
    );
    // End failed/timed-out attempts as well, before allowing periodic scans.
    esp_wifi_disconnect();
    is_connecting_ = false;

    if (!stopping_ && (bits & WIFI_GOT_IP_BIT)) {
        ESP_LOGI(TAG, "Connected to WiFi %s", ssid.c_str());
        return true;
    } else {
        ESP_LOGE(TAG, "Failed to connect to WiFi %s", ssid.c_str());
        return false;
    }
}

bool WifiConfigurationAp::Save(const std::string &ssid, const std::string &password)
{
    ESP_LOGI(TAG, "Save SSID %s %d", ssid.c_str(), ssid.length());
    return !stopping_ && SsidManager::GetInstance().AddSsid(ssid, password);
}

void WifiConfigurationAp::OnExitRequested(std::function<void()> callback)
{
    on_exit_requested_ = callback;
}

struct WifiConfigurationAp::ProvisionJob {
    WifiConfigurationAp* self;
    uint32_t session;
    uint32_t attempt;
    std::string ssid;
    std::string password;
};

uint32_t WifiConfigurationAp::CurrentSession()
{
    std::lock_guard<std::mutex> lock(provision_mutex_);
    return provision_.session();
}

void WifiConfigurationAp::StartProvisionWorker(uint32_t session, uint32_t attempt,
                                               std::string ssid, std::string password)
{
    auto* job = new (std::nothrow) ProvisionJob{this, session, attempt, std::move(ssid), std::move(password)};
    ++provision_workers_;
    // The same stack the test had on the HTTP task: Save() writes NVS.
    if (job && xTaskCreate(&WifiConfigurationAp::ProvisionTask, "wifi_prov", 8192, job, 5, nullptr) == pdPASS) {
        return;
    }
    ESP_LOGE(TAG, "Provisioning worker not started");
    delete job;
    --provision_workers_;
    std::lock_guard<std::mutex> lock(provision_mutex_);
    provision_.Finish(session, attempt, provisioning::Failure::Connect);
}

void WifiConfigurationAp::ProvisionTask(void* arg)
{
    std::unique_ptr<ProvisionJob> job(static_cast<ProvisionJob*>(arg));
    auto* self = job->self;
    const uint32_t session = job->session;
    vTaskDelay(pdMS_TO_TICKS(kProvisionStartDelayMs));

    bool current = false;
    {
        std::lock_guard<std::mutex> lock(self->provision_mutex_);
        current = self->provision_.Current(session, job->attempt);
    }
    auto failure = provisioning::Failure::Stopped;
    if (current && !self->stopping_) {
        if (!self->ConnectToWifi(job->ssid, job->password)) {
            failure = self->stopping_ ? provisioning::Failure::Stopped : provisioning::Failure::Connect;
        } else if (!self->Save(job->ssid, job->password)) {
            failure = self->stopping_ ? provisioning::Failure::Stopped : provisioning::Failure::Save;
        } else {
            failure = provisioning::Failure::None;
        }
    }
    bool saved = false;
    {
        std::lock_guard<std::mutex> lock(self->provision_mutex_);
        saved = self->provision_.Finish(session, job->attempt, failure) &&
                failure == provisioning::Failure::None;
    }
    ESP_LOGI(TAG, "Provisioning attempt %" PRIu32 ": %s", job->attempt,
             saved ? "saved" : provisioning::FailureName(failure));
    job.reset();
    // From here on only the tracker is touched, under its lock, and this
    // object outlives every portal session: Stop() need not wait any longer.
    --self->provision_workers_;

    if (saved) {
        vTaskDelay(pdMS_TO_TICKS(kProvisionFallbackExitMs));
        self->RequestExit(provisioning::ExitReason::Fallback, session);
    }
    vTaskDelete(nullptr);
}

void WifiConfigurationAp::RequestExit(provisioning::ExitReason reason, uint32_t session)
{
    {
        std::lock_guard<std::mutex> lock(provision_mutex_);
        if (!provision_.TakeExit(session, reason)) return;
    }
    struct ExitJob {
        WifiConfigurationAp* self;
        uint32_t session;
        uint32_t delay_ms;
    };
    // The success page must finish loading before the hotspot goes away.
    const uint32_t delay_ms = reason == provisioning::ExitReason::DonePage ? 1000 : 200;
    ESP_LOGI(TAG, "Exiting config mode in %" PRIu32 " ms (reason %d)", delay_ms, static_cast<int>(reason));
    auto* job = new (std::nothrow) ExitJob{this, session, delay_ms};
    auto task = [](void* ctx) {
        std::unique_ptr<ExitJob> job(static_cast<ExitJob*>(ctx));
        vTaskDelay(pdMS_TO_TICKS(job->delay_ms));
        auto* self = job->self;
        bool current = false;
        {
            std::lock_guard<std::mutex> lock(self->provision_mutex_);
            current = self->provision_.Current(job->session);
        }
        // A portal closed by hand meanwhile (or reopened) is not this exit's.
        if (current && !self->stopping_ && self->on_exit_requested_) {
            self->on_exit_requested_();
        }
        job.reset();
        vTaskDelete(nullptr);
    };
    if (!job || xTaskCreate(task, "exit_config_task", 8192, job, 5, nullptr) != pdPASS) {
        delete job;
        ESP_LOGE(TAG, "Config exit task not started");
    }
}

void WifiConfigurationAp::WifiEventHandler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data)
{
    WifiConfigurationAp* self = static_cast<WifiConfigurationAp*>(arg);
    if (event_id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t* event = (wifi_event_ap_staconnected_t*) event_data;
        ESP_LOGI(TAG, "Station " MACSTR " joined, AID=%d", MAC2STR(event->mac), event->aid);
    } else if (event_id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t* event = (wifi_event_ap_stadisconnected_t*) event_data;
        ESP_LOGI(TAG, "Station " MACSTR " left, AID=%d", MAC2STR(event->mac), event->aid);
    } else if (event_id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "Associated with WiFi, waiting for IP address");
    } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
        auto* event = static_cast<wifi_event_sta_disconnected_t*>(event_data);
        ESP_LOGW(TAG, "WiFi disconnected during provisioning: reason=%u", event->reason);
        xEventGroupSetBits(self->event_group_, WIFI_FAIL_BIT);
    } else if (event_id == WIFI_EVENT_SCAN_DONE) {
        std::lock_guard<std::mutex> lock(self->mutex_);
        uint16_t ap_num = 0;
        esp_wifi_scan_get_ap_num(&ap_num);

        self->ap_records_.resize(ap_num);
        esp_wifi_scan_get_ap_records(&ap_num, self->ap_records_.data());


    }
}

void WifiConfigurationAp::IpEventHandler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data)
{
    WifiConfigurationAp* self = static_cast<WifiConfigurationAp*>(arg);
    if (event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "Got IP:" IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(self->event_group_, WIFI_GOT_IP_BIT);
    }
}

#if !CONFIG_IDF_TARGET_ESP32P4
void WifiConfigurationAp::StartSmartConfig()
{
    // 注册SmartConfig事件处理器
    ESP_ERROR_CHECK(esp_event_handler_instance_register(SC_EVENT, ESP_EVENT_ANY_ID,
                                                        &WifiConfigurationAp::SmartConfigEventHandler, this, &sc_event_instance_));

    // 初始化SmartConfig配置
    smartconfig_start_config_t cfg = SMARTCONFIG_START_CONFIG_DEFAULT();
    // cfg.esp_touch_v2_enable_crypt = true;
    // cfg.esp_touch_v2_key = "1234567890123456"; // 设置16字节加密密钥

    // 启动SmartConfig服务
    ESP_ERROR_CHECK(esp_smartconfig_start(&cfg));
    ESP_LOGI(TAG, "SmartConfig started");
}

void WifiConfigurationAp::SmartConfigEventHandler(void *arg, esp_event_base_t event_base,
                                                  int32_t event_id, void *event_data)
{
    WifiConfigurationAp *self = static_cast<WifiConfigurationAp *>(arg);

    if (event_base == SC_EVENT){
        switch (event_id){
        case SC_EVENT_SCAN_DONE:
            ESP_LOGI(TAG, "SmartConfig scan done");
            break;
        case SC_EVENT_FOUND_CHANNEL:
            ESP_LOGI(TAG, "Found SmartConfig channel");
            break;
        case SC_EVENT_GOT_SSID_PSWD:{
            ESP_LOGI(TAG, "Got SmartConfig credentials");
            smartconfig_event_got_ssid_pswd_t *evt = (smartconfig_event_got_ssid_pswd_t *)event_data;

            char ssid[32], password[64];
            memcpy(ssid, evt->ssid, sizeof(evt->ssid));
            memcpy(password, evt->password, sizeof(evt->password));
            // 尝试连接WiFi会失败，故不连接
            if (!self->Save(ssid, password)) break;
            // 延迟退出配网模式
            xTaskCreate([](void *ctx){
                ESP_LOGI(TAG, "Exiting config mode in 1 second");
                vTaskDelay(pdMS_TO_TICKS(1000));
                auto* self = static_cast<WifiConfigurationAp*>(ctx);
                if (self->on_exit_requested_) {
                    self->on_exit_requested_();
                }
                vTaskDelete(NULL);
            }, "exit_config_task", 8192, self, 5, NULL);
            break;
        }
        case SC_EVENT_SEND_ACK_DONE:
            ESP_LOGI(TAG, "SmartConfig ACK sent");
            esp_smartconfig_stop();
            break;
        }
    }
}
#endif // !CONFIG_IDF_TARGET_ESP32P4

void WifiConfigurationAp::Stop() {
    stopping_ = true;
    if (event_group_) xEventGroupSetBits(event_group_, WIFI_FAIL_BIT);
    // The fail bit ends a running credential test at once. Wait for it: its
    // closing esp_wifi_disconnect() must not land on the radio's next owner.
    for (int i = 0; provision_workers_.load() > 0 && i < 100; ++i) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
#if !CONFIG_IDF_TARGET_ESP32P4
    // 停止SmartConfig服务
    if (sc_event_instance_) {
        esp_event_handler_instance_unregister(SC_EVENT, ESP_EVENT_ANY_ID, sc_event_instance_);
        sc_event_instance_ = nullptr;
    }
    esp_smartconfig_stop();
#endif

    // Let in-flight radio callbacks finish before releasing their resources.
    if (instance_any_id_) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, instance_any_id_);
        instance_any_id_ = nullptr;
    }
    if (instance_got_ip_) {
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, instance_got_ip_);
        instance_got_ip_ = nullptr;
    }

    // 停止定时器
    if (scan_timer_) {
        esp_timer_stop(scan_timer_);
        esp_timer_delete(scan_timer_);
        scan_timer_ = nullptr;
    }

    // 停止Web服务器
    if (server_) {
        httpd_stop(server_);
        server_ = nullptr;
    }

    // 停止DNS服务器
    if (dns_server_) {
        dns_server_->Stop();
        dns_server_.reset();
    }

    // 停止WiFi（但不 deinit，WiFi 驱动由 WifiManager 管理）
    esp_wifi_stop();
    
    // 销毁网络接口
    if (ap_netif_) {
        esp_netif_destroy_default_wifi(ap_netif_);
        ap_netif_ = nullptr;
    }
    // Before WifiStation::Start() creates its own default station interface.
    if (sta_netif_) {
        esp_netif_destroy_default_wifi(sta_netif_);
        sta_netif_ = nullptr;
    }

    ESP_LOGI(TAG, "Wifi configuration AP stopped");
}
