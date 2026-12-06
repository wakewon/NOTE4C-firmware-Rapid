#pragma once

#include <cstddef>
#include <cstdint>

#include <esp_err.h>
#include <esp_http_server.h>

// Web pages are stored in flash as gzip members built by gzip_web_page.py
// (gzip_page_embed() in CMake). Served as-is they took ~213 KB of the app
// partition; compressed they take ~70 KB.
#define GZIP_PAGE_DECLARE(name)                                                      \
    extern const uint8_t name##_html_gz_start[] asm("_binary_" #name "_html_gz_start"); \
    extern const uint8_t name##_html_gz_end[] asm("_binary_" #name "_html_gz_end")

#define GZIP_PAGE(name) \
    ::gzip_page::Page { name##_html_gz_start, name##_html_gz_end }

namespace gzip_page {

struct Page {
    const uint8_t* start;
    const uint8_t* end;
};

// Sends the page body with whatever status, type and headers the caller has
// already set. A client that accepts gzip receives the stored member with
// Content-Encoding: gzip. Any other client, or a response whose header table
// is already full, gets the page inflated on the device (ROM tinfl, buffer in
// PSRAM), so the page reads the same in every client.
esp_err_t Send(httpd_req_t* req, const Page& page);

// Inflated page length, from the member's ISIZE trailer.
size_t RawSize(const Page& page);

}  // namespace gzip_page
