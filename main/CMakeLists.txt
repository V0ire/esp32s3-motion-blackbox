idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES
        blackbox_core
        blackbox_storage
        blackbox_imu_i2c
        blackbox_imu_spi
        blackbox_interface
    PRIV_REQUIRES
        esp_driver_gpio
        esp_timer
        freertos
        log
        nvs_flash
)
