idf_component_register(
    SRCS "blackbox_interface.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_wifi esp_netif esp_event esp_http_server esp_driver_gpio freertos blackbox_storage
    PRIV_REQUIRES log
)
