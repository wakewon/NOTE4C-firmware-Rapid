#pragma once
#include "esp_http_client.h"
inline int64_t esp_timer_get_time() { return http_fixture::now_us; }
