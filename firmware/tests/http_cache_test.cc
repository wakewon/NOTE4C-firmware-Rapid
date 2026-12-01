#include "common/bounded_http_get.h"
#include "common/holiday_fetcher.h"
#include "nvs_flash.h"
#include <cassert>
#include <cstdio>
#include <vector>

static std::vector<uint8_t> saved;
static bool fail_save = false;
int nvs_set_blob(nvs_handle_t, const char*, const void* src, size_t size) {
    if (fail_save) return ESP_FAIL;
    auto* start = static_cast<const uint8_t*>(src);
    saved.assign(start, start + size);
    return ESP_OK;
}
int nvs_get_blob(nvs_handle_t, const char*, void* dst, size_t* size) {
    if (saved.empty()) return ESP_ERR_NVS_NOT_FOUND;
    if (dst && *size < saved.size()) return ESP_ERR_NVS_INVALID_LENGTH;
    if (dst) memcpy(dst, saved.data(), saved.size());
    *size = saved.size();
    return ESP_OK;
}

int main() {
    using http_fixture::response;
    char data[512]{};
    auto get = [&](bool redirects = true) {
        const int n = bounded_http::Get("http://fixture.test/data", data, sizeof(data), 500, redirects);
        assert(http_fixture::active_clients == 0);
        return n;
    };
    response.body.assign(sizeof(data), 'a');
    assert(get() == sizeof(data) && std::string(data, sizeof(data)) == response.body);
    response.redirects = 3;
    assert(get() == sizeof(data));
    response.redirects = 1;
    assert(get(false) < 0);
    response.redirects = 4;
    assert(get() < 0);
    response.redirects = 0;
    response.body += "b";
    assert(get() < 0);
    response.body = "short";
    response.declared = 100;
    response.complete = false;
    assert(get() < 0);
    response.declared = -1;
    response.complete = true;
    assert(get() < 0);
    response = {};
    response.body.assign(400, 'a');
    response.read_cost_us = 200000;
    assert(get() < 0);
    response = {};
    response.body =
        R"({"code":0,"holiday":{"01-01":{"date":"2026-01-01","name":"元旦","rest":0,"holiday":true},"01-04":{"date":"2026-01-04","name":"补班","rest":2,"holiday":false}}})";
    assert(holiday_fetcher::Fetch(2026));
    assert(holiday_fetcher::IsHoliday(2026, 1, 1));
    assert(!strcmp(holiday_fetcher::GetHolidayName(2026, 1, 1), "元旦"));
    assert(holiday_fetcher::IsMakeupWorkday(2026, 1, 4));
    auto initial = saved;
    response.body = R"({"code":0,"holiday":{"01-02":{"date":"2026-01-02","name":"假日","holiday":true}}})";
    fail_save = true;
    assert(!holiday_fetcher::Fetch(2026) && saved == initial);
    fail_save = false;
    for (auto invalid :
         {R"({"code":1})", R"({"code":0,"holiday":{}})",
          R"({"code":0,"holiday":{"x":{"date":"2026-02-31","name":"假日","holiday":true}}})"}) {
        response.body = invalid;
        assert(!holiday_fetcher::Fetch(2026));
    }
    assert(holiday_fetcher::IsHoliday(2026, 1, 1) && !holiday_fetcher::IsHoliday(2026, 1, 2));
    assert(saved == initial && http_fixture::active_clients == 0);
    puts("HTTP boundaries, time budget, redirects and holiday cache publication passed.");
}
