idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "." "../../main"
    REQUIRES blackbox_storage blackbox_imu_i2c blackbox_imu_spi esp_driver_gpio esp_driver_i2c esp_timer freertos log
)
