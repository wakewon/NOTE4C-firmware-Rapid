#include "gzip_page.h"

#include <cstring>
#include <memory>
#include <new>
#include <strings.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <miniz.h>

namespace gzip_page {
namespace {

constexpr char kTag[] = "GzipPage";
// gzip_web_page.py writes FLG=0, so the deflate stream starts right after the
// fixed 10-byte header and is followed by CRC32 and ISIZE.
constexpr size_t kHeaderSize = 10;
constexpr size_t kTrailerSize = 8;

struct HeapFree {
    void operator()(void* p) const { heap_caps_free(p); }
};

void* AllocPreferPsram(size_t size) {
    void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : heap_caps_malloc(size, MALLOC_CAP_8BIT);
}

bool WellFormed(const Page& page) {
    const size_t size = page.end - page.start;
    return size > kHeaderSize + kTrailerSize && page.start[0] == 0x1f && page.start[1] == 0x8b &&
           page.start[2] == 8 && page.start[3] == 0;
}

char* Trim(char* s) {
    while (*s == ' ' || *s == '\t') ++s;
    char* end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t')) *--end = '\0';
    return s;
}

// RFC 9110 Accept-Encoding: "gzip" listed without q=0. "*" is not taken as
// consent, which only costs such a client the inflated copy.
bool AcceptsGzip(httpd_req_t* req) {
    const size_t length = httpd_req_get_hdr_value_len(req, "Accept-Encoding");
    if (length == 0 || length > 512) return false;
    std::unique_ptr<char[]> value(new (std::nothrow) char[length + 1]);
    if (!value || httpd_req_get_hdr_value_str(req, "Accept-Encoding", value.get(), length + 1) != ESP_OK)
        return false;
    char* save = nullptr;
    for (char* item = strtok_r(value.get(), ",", &save); item; item = strtok_r(nullptr, ",", &save)) {
        char* params = strchr(item, ';');
        if (params) *params++ = '\0';
        if (strcasecmp(Trim(item), "gzip") != 0) continue;
        bool refused = false;
        while (params) {
            char* next = strchr(params, ';');
            if (next) *next++ = '\0';
            const char* param = Trim(params);
            if ((param[0] == 'q' || param[0] == 'Q') && param[1] == '=')
                refused = strspn(param + 2, "0.") == strlen(param + 2);
            params = next;
        }
        return !refused;
    }
    return false;
}

esp_err_t SendInflated(httpd_req_t* req, const Page& page) {
    const size_t raw = RawSize(page);
    std::unique_ptr<uint8_t, HeapFree> out(static_cast<uint8_t*>(AllocPreferPsram(raw)));
    std::unique_ptr<tinfl_decompressor, HeapFree> inflater(
        static_cast<tinfl_decompressor*>(AllocPreferPsram(sizeof(tinfl_decompressor))));
    if (!out || !inflater) {
        ESP_LOGE(kTag, "No memory to inflate a %u-byte page", static_cast<unsigned>(raw));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }
    tinfl_init(inflater.get());
    size_t in_size = (page.end - page.start) - kHeaderSize - kTrailerSize;
    size_t out_size = raw;
    const tinfl_status status = tinfl_decompress(inflater.get(), page.start + kHeaderSize, &in_size,
                                                 out.get(), out.get(), &out_size,
                                                 TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    if (status != TINFL_STATUS_DONE || out_size != raw) {
        ESP_LOGE(kTag, "Inflate failed: status=%d out=%u/%u", static_cast<int>(status),
                 static_cast<unsigned>(out_size), static_cast<unsigned>(raw));
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Page unavailable");
    }
    return httpd_resp_send(req, req->method == HTTP_HEAD ? nullptr : reinterpret_cast<const char*>(out.get()),
                           raw);
}

}  // namespace

size_t RawSize(const Page& page) {
    if (!WellFormed(page)) return 0;
    const uint8_t* isize = page.end - 4;
    return isize[0] | isize[1] << 8 | isize[2] << 16 | static_cast<size_t>(isize[3]) << 24;
}

esp_err_t Send(httpd_req_t* req, const Page& page) {
    if (!WellFormed(page)) {
        ESP_LOGE(kTag, "Embedded page is not a gzip member");
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Page unavailable");
    }
    if (AcceptsGzip(req) && httpd_resp_set_hdr(req, "Content-Encoding", "gzip") == ESP_OK) {
        const size_t size = page.end - page.start;
        return httpd_resp_send(req, req->method == HTTP_HEAD ? nullptr : reinterpret_cast<const char*>(page.start),
                               size);
    }
    return SendInflated(req, page);
}

}  // namespace gzip_page
