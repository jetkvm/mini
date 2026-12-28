idf_component_register(
    SRCS "api_core.c" "jetkvm_api.c"
    INCLUDE_DIRS "include"
    REQUIRES freertos nvs_flash
    PRIV_REQUIRES app_update esp_timer jetkvm_time_sync mbedtls
)
