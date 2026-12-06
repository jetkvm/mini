idf_component_register(SRCS "jetkvm_camera.c" "jetkvm_camera_jpeg.c" INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES esp_timer freertos heap jetkvm_memory_policy espressif__esp_tinyusb)

target_compile_options(${COMPONENT_LIB} PRIVATE -Werror)
