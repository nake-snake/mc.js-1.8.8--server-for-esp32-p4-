idf_component_register(
    SRCS "mc_server.c" "mc_world188.c" "mc_save.c" "mc_wifi.c" "mc_http.c"
         "mc_ws.c" "mc_eagler.c" "mc_proto.c" "mc_publicip.c"
    INCLUDE_DIRS "."
    REQUIRES esp_wifi esp_wifi_remote esp_netif esp_event nvs_flash
             esp_http_server esp_http_client sdmmc fatfs esp_driver_gpio esp_driver_uart driver
             heap esp_hw_support esp_common freertos mbedtls
)
