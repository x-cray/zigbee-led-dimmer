# Battery Zigbee LED dimmer (Seeed XIAO ESP32-C6 or ESP32-H2 SuperMini)
# Built against ESP-IDF v5.5.x and esp-zigbee-lib 2.1.x (fetched by the IDF component manager).
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Only build what main needs; keeps the image small and the build quick.
set(COMPONENTS main)

project(zigbee_led_dimmer)
