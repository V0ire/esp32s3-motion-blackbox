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
        esp_timer
        freertos
        log
)
