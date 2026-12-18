idf_component_register(
    SRCS "api_core.c" "api_actions.c" "jetkvm_api.c"
    INCLUDE_DIRS "include"
    REQUIRES freertos nvs_flash espressif__cjson
    PRIV_REQUIRES esp_timer jetkvm_time_sync mbedtls
)
