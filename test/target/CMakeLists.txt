# Test app for the Seeed XIAO ESP32-C6: the firmware's dimmer, battery and board code on the
# real chip, with ESP-IDF's Unity test runner. No Zigbee stack in here.
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Only build what main needs.
set(COMPONENTS main)

project(zigbee_led_dimmer_board_tests)
