#pragma once

#include <algorithm>
#include <cstdint>
#include "http_budget.h"
#include <memory>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_timer.h>

namespace bounded_http {
// Read one complete 200 response. The budget covers connects, redirects,
// headers and body together. Callers reserve their own NUL byte for text.
inline int Get(const char* url, void* output, int capacity, int timeout_ms, bool follow_redirects) {
    if (!url || !output || capacity <= 0 || timeout_ms <= 0) return -1;
    esp_http_client_config_t cfg{};
    cfg.url = url;
    cfg.timeout_ms = timeout_ms;
    cfg.disable_auto_redirect = true;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    auto* client = esp_http_client_init(&cfg);
    if (!client) return -1;
    std::unique_ptr<esp_http_client, decltype(&esp_http_client_cleanup)> guard(client,
                                                                               esp_http_client_cleanup);
    Budget budget(timeout_ms, timeout_ms);
    for (int hop = 0; hop <= 3; ++hop) {
        if (!budget.Next(client) || esp_http_client_open(client, 0) != ESP_OK || !budget.Next(client))
            return -1;
        const auto declared = esp_http_client_fetch_headers(client);
        if (declared < 0) return -1;
        const int status = esp_http_client_get_status_code(client);
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            if (!follow_redirects || hop == 3 || esp_http_client_set_redirection(client) != ESP_OK) return -1;
            esp_http_client_close(client);
            continue;
        }
        if (status != 200 || declared > capacity) return -1;
        int used = 0;
        char extra;
        for (;;) {
            if (!budget.Next(client)) return -1;
            const int room = capacity - used;
            char* dst = room ? static_cast<char*>(output) + used : &extra;
            const int n = esp_http_client_read(client, dst, room ? std::min(room, 2048) : 1);
            if (n < 0 || n > room) return -1;
            if (!n) return esp_http_client_is_complete_data_received(client) ? used : -1;
            used += n;
        }
    }
    return -1;
}
}  // namespace bounded_http
