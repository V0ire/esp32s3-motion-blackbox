idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "." "../../main"
    REQUIRES blackbox_storage esp_driver_gpio esp_driver_spi freertos log
)
