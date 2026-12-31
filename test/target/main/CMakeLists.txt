set(firmware "${CMAKE_CURRENT_LIST_DIR}/../../../main")
set(cases "${CMAKE_CURRENT_LIST_DIR}/../../cases")

idf_component_register(SRCS "test_main.c" "port_target.c" "test_board.c"
                            "${cases}/test_dimmer.c"
                            "${firmware}/dimmer.c" "${firmware}/battery.c" "${firmware}/board.c"
                       PRIV_INCLUDE_DIRS "." "${cases}" "${firmware}"
                       PRIV_REQUIRES unity esp_pm esp_timer esp_driver_gpio esp_driver_ledc esp_adc
                                     esp_driver_usb_serial_jtag
                       # Link every object: a test case registers itself from a constructor, and
                       # nothing refers to its file by name.
                       WHOLE_ARCHIVE)
