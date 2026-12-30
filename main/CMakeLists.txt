idf_component_register(SRCS "main.c" "dimmer.c" "battery.c" "board.c"
                       PRIV_INCLUDE_DIRS "."
                       PRIV_REQUIRES nvs_flash esp_pm esp_timer esp_driver_gpio esp_driver_ledc esp_adc)
