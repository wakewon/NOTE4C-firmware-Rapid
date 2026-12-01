#pragma once

#include "esp_partition.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>

namespace http_fixture {
struct Response {
    std::string body;
    int64_t declared = 0;
    int status = 200;
    bool complete = true;
    int redirects = 0;
    int64_t read_cost_us = 0;
};
inline Response response;
inline int active_clients = 0;
inline int64_t now_us = 0;
}  // namespace http_fixture

struct esp_http_client {
    size_t offset = 0;
};
using esp_http_client_handle_t = esp_http_client*;
struct esp_http_client_config_t {
    const char* url;
    int timeout_ms;
    bool disable_auto_redirect;
    int (*crt_bundle_attach)(void*);
};
inline esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t*) {
    ++http_fixture::active_clients;
    return new esp_http_client{};
}
inline int esp_http_client_cleanup(esp_http_client_handle_t client) {
    delete client;
    --http_fixture::active_clients;
    return ESP_OK;
}
inline int esp_http_client_open(esp_http_client_handle_t, int) { return ESP_OK; }
inline int esp_http_client_close(esp_http_client_handle_t) { return ESP_OK; }
inline int esp_http_client_set_timeout_ms(esp_http_client_handle_t, int) { return ESP_OK; }
inline int64_t esp_http_client_fetch_headers(esp_http_client_handle_t) {
    return http_fixture::response.declared;
}
inline int esp_http_client_get_status_code(esp_http_client_handle_t) {
    return http_fixture::response.redirects ? 302 : http_fixture::response.status;
}
inline int esp_http_client_set_redirection(esp_http_client_handle_t) {
    --http_fixture::response.redirects;
    return ESP_OK;
}
inline int esp_http_client_read(esp_http_client_handle_t client, char* dst, int capacity) {
    auto& r = http_fixture::response;
    const auto n = std::min({size_t(capacity), size_t(80), r.body.size() - client->offset});
    std::memcpy(dst, r.body.data() + client->offset, n);
    client->offset += n;
    http_fixture::now_us += r.read_cost_us;
    return int(n);
}
inline bool esp_http_client_is_complete_data_received(esp_http_client_handle_t) {
    return http_fixture::response.complete;
}
