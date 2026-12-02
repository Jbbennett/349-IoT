idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES driver mbedtls esp_event esp_http_client esp_http_server esp_netif esp_timer esp_wifi mqtt nvs_flash
)
