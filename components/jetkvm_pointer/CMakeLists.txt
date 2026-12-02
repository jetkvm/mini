idf_component_register(
    SRCS "jetkvm_pointer.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES control_protocol jetkvm_hid_input jetkvm_usb_hid jetkvm_usb_service log nvs_flash
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Werror)
