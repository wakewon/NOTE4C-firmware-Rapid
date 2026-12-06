idf_component_register(
    SRCS "gzip_page.cc"
    INCLUDE_DIRS "include"
    REQUIRES esp_http_server
    PRIV_REQUIRES esp_rom heap log
)
