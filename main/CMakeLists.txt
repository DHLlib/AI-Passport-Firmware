idf_component_register(
    SRCS "main.c"
         "demo_navigation.c"
         "ui_pixel.c"
         "ui_pixel_math.c"
         "demo_display.c"
         "demo_button.c"
         "demo_audio.c"
         "demo_battery.c"
         "demo_radio.c"
         "demo_wifi.c"
         "demo_ble.c"
         "demo_low_power.c"
         "agent_notify.c"
         "agent_board.c"
         "agent_protocol.c"
         "agent_sfx.c"
         "demo_agent_notify.c"
    INCLUDE_DIRS "."
    REQUIRES bsp bt esp_event esp_hw_support esp_http_server esp_netif esp_timer esp_wifi driver json lwip nvs_flash
    PRIV_REQUIRES esp_app_format
)

target_sources(${COMPONENT_LIB} PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../assets/fonts/app_font_14_cjk.c"
    "${CMAKE_CURRENT_LIST_DIR}/../assets/fonts/app_font_16_cjk.c"
    "${CMAKE_CURRENT_LIST_DIR}/../assets/fonts/app_font_20_cjk.c"
)
