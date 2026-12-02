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
    std::string content_type;
};
inline Response response;
inline int active_clients = 0;
inline int64_t now_us = 0;
inline int initial_timeout_ms = 0;
inline int last_timeout_ms = 0;
}  // namespace http_fixture

enum { HTTP_METHOD_POST, HTTP_EVENT_ON_HEADER };
struct esp_http_client_event_t {
    int event_id;
    const char* header_key;
    const char* header_value;
    void* user_data;
};
using http_handler_t = esp_err_t (*)(esp_http_client_event_t*);
struct esp_http_client {
    size_t offset = 0;
    http_handler_t handler = nullptr;
    void* user_data = nullptr;
};
using esp_http_client_handle_t = esp_http_client*;
struct esp_http_client_config_t {
    const char* url;
    int timeout_ms;
    bool disable_auto_redirect;
    int (*crt_bundle_attach)(void*);
    int method;
    int max_authorization_retries;
    http_handler_t event_handler;
    void* user_data;
};
inline esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* cfg) {
    ++http_fixture::active_clients;
    http_fixture::initial_timeout_ms = cfg->timeout_ms;
    return new esp_http_client{0, cfg->event_handler, cfg->user_data};
}
inline int esp_http_client_cleanup(esp_http_client_handle_t client) {
    delete client;
    --http_fixture::active_clients;
    return ESP_OK;
}
inline int esp_http_client_open(esp_http_client_handle_t, int) { return ESP_OK; }
inline int esp_http_client_close(esp_http_client_handle_t) { return ESP_OK; }
inline int esp_http_client_set_header(esp_http_client_handle_t, const char*, const char*) { return ESP_OK; }
inline int esp_http_client_write(esp_http_client_handle_t, const char*, int length) { return length; }
inline int esp_http_client_set_timeout_ms(esp_http_client_handle_t, int ms) {
    http_fixture::last_timeout_ms = ms;
    return ESP_OK;
}
inline int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client) {
    if (client->handler && !http_fixture::response.content_type.empty()) {
        esp_http_client_event_t event{HTTP_EVENT_ON_HEADER, "Content-Type",
                                      http_fixture::response.content_type.c_str(), client->user_data};
        client->handler(&event);
    }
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
