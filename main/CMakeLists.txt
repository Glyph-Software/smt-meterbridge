idf_component_register(
    SRCS "app_main.cpp"
         "display/lcd.c" "display/gfx.c" "display/font.c"
         "led/rgb_led.c"
         "net/net.c" "net/mdns_lite.c" "net/mdns_pkt.c"
         "ota/ota.c"
         "smt/smt_client.c" "smt/smt_parse.c" "smt/smt_logic.c"
         "matter/matter_meter.cpp"
         "ui/pm_ui.c"
    INCLUDE_DIRS "." "config" "display" "led" "net" "ota" "smt" "matter" "ui"
    REQUIRES esp_lcd esp_driver_spi esp_driver_gpio esp_driver_rmt esp_timer esp_wifi esp_netif
             esp_event nvs_flash esp_http_client esp-tls mbedtls json esp_app_format lwip
             app_update esp_http_server bootloader_support
)
target_compile_options(${COMPONENT_LIB} PRIVATE "-DCHIP_HAVE_CONFIG_H")

# Secrets live in git-ignored headers next to their .example templates. CONFIGURE_DEPENDS makes
# the build notice when one is created or deleted, so a plain `idf.py build` picks it up.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    file(GLOB _smt CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/config/smt_secrets.h")
    if(_smt)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE HAVE_SMT_SECRETS=1)
        message(STATUS "smart meter: main/config/smt_secrets.h found")
    else()
        message(STATUS "smart meter: main/config/smt_secrets.h not found - the display will ask for it")
    endif()
    file(GLOB _wifi CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/config/wifi_secrets.h")
    if(_wifi)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE HAVE_WIFI_SECRETS=1)
        message(STATUS "smart meter: main/config/wifi_secrets.h found - joins that Wi-Fi until paired")
    endif()
    # Web OTA password (see ota_secrets.h.example). Without it the update server is not started.
    file(GLOB _ota CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/config/ota_secrets.h")
    if(_ota)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE HAVE_OTA_SECRETS=1)
        message(STATUS "smart meter: main/config/ota_secrets.h found - web OTA at http://meterbridge.local/")
    else()
        message(STATUS "smart meter: main/config/ota_secrets.h not found - web OTA disabled")
    endif()
endif()
