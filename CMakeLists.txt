# Smart Meter Texas MeterBridge: smart meter display + Matter energy sensor
# Waveshare ESP32-C6-LCD-1.47, ESP-IDF v5.5.x, esp-matter 1.6 (managed component)
cmake_minimum_required(VERSION 3.16)

# Firmware version shown in the boot log. Bump it for each release.
set(PROJECT_VER "0.2.0")
set(PROJECT_VER_NUMBER 2)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Internal name, kept from the first release: web OTA only accepts images with the same
# project name, so changing it would need one USB flash (`idf.py flash`).
project(smart_meter_display)

# Same flags as esp-matter's managed_component_light example.
idf_build_set_property(CXX_COMPILE_OPTIONS "-std=gnu++17;-DCHIP_HAVE_CONFIG_H" APPEND)
idf_build_set_property(COMPILE_OPTIONS "-Wno-format-nonliteral;-Wno-format-security" APPEND)
