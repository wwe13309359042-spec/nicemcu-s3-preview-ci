idf_component_register(
    SRCS "main.c" "adb_host.c" "adb_key.c" "stripe.c"
    INCLUDE_DIRS "."
    REQUIRES usb mbedtls nvs_flash esp_timer driver esp_driver_rmt
)
