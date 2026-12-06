idf_component_register(
    SRCS
        "wifi_manager.cc"
        "wifi_configuration_ap.cc"
        "wifi_station.cc"
        "ssid_manager.cc"
        "dns_server.cc"
    INCLUDE_DIRS
        "include"
    REQUIRES
    	"esp_timer"
        "esp_http_server"
        "esp_wifi"
        "nvs_flash"
        "cjson"
        "gzip_page"
)

gzip_page_embed(${COMPONENT_LIB} wifi_configuration "assets/wifi_configuration.html")
gzip_page_embed(${COMPONENT_LIB} wifi_configuration_done "assets/wifi_configuration_done.html")
