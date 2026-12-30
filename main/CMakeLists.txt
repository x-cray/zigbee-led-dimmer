idf_component_register(SRCS "main.c" "dimmer.c" "battery.c" "board.c" "zb_log.c"
                       PRIV_INCLUDE_DIRS "."
                       PRIV_REQUIRES nvs_flash esp_pm esp_timer esp_driver_gpio esp_driver_ledc esp_adc
                                     esp_driver_usb_serial_jtag
                       # Link every object of this component. zb_log.c replaces a weak function of
                       # the Zigbee library; nothing refers to that file by name, so without this
                       # the linker keeps the library's version.
                       WHOLE_ARCHIVE)
