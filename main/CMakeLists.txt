idf_component_register(
    SRCS "app_main.c" "relay.c" "auth.c" "api.c" "network.c" "sensors.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_wifi esp_event esp_netif esp_driver_gpio esp_driver_i2c esp_https_server cjson mbedtls lwip esp_timer esp_hw_support esp_app_format spi_flash
    EMBED_TXTFILES "certs/server.crt" "certs/server.key"
)
