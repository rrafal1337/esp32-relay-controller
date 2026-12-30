idf_component_register(
    SRCS "app_main.c" "relay.c" "auth.c" "api.c" "network.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_wifi esp_event esp_netif driver esp_https_server json mdns mbedtls
    EMBED_TXTFILES "certs/server.crt" "certs/server.key"
)
