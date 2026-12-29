idf_component_register(SRCS "main.c" "board_display.c" "board_imu.c" "board_audio.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES sparkler esp_lcd esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_spi
        esp_timer log freertos)
