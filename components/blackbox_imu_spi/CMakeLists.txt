idf_component_register(
    SRCS "blackbox_imu_spi.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_spi esp_driver_gpio esp_timer
    PRIV_REQUIRES freertos log
)
