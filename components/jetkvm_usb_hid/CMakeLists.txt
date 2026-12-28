idf_component_register(
    SRCS "jetkvm_usb_hid.c" "keyboard_rollover.c" "cdrom_toc.c"
    INCLUDE_DIRS "include"
    REQUIRES jetkvm_virtual_media esp_timer jetkvm_audio jetkvm_camera jetkvm_identity)

# The USB owner's stack is 6 KiB: jetkvm_virtual_media_state_t must not be on
# it.
target_compile_options(${COMPONENT_LIB} PRIVATE -Werror -Wframe-larger-than=2048)
