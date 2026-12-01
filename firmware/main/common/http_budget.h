#pragma once
#include <algorithm>
#include <cstdint>
#include <esp_http_client.h>
#include <esp_timer.h>

namespace bounded_http {
class Budget {
   public:
    Budget(int total_ms, int io_ms)
        : until_(esp_timer_get_time() + int64_t(total_ms) * 1000), io_ms_(io_ms) {}
    bool Next(esp_http_client_handle_t client) const {
        const auto left = std::min<int64_t>(io_ms_, (until_ - esp_timer_get_time()) / 1000);
        return left > 0 && esp_http_client_set_timeout_ms(client, static_cast<int>(left)) == ESP_OK;
    }

   private:
    int64_t until_;
    int io_ms_;
};
}  // namespace bounded_http
