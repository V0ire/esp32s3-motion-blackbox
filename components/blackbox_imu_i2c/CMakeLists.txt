idf_component_register(
    SRCS "blackbox_imu_i2c.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c esp_driver_gpio esp_timer
    PRIV_REQUIRES log freertos
)
