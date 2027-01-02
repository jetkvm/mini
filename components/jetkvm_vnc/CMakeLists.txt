idf_component_register(
    SRCS "rfb_auth.c" "rfb_codec.c" "rfb_keys.c" "rfb_tiles.c" "vnc_frame.c"
         "vnc_server.c" "vnc_settings.c"
    INCLUDE_DIRS "include"
    REQUIRES control_protocol
    PRIV_REQUIRES esp_hw_support esp_timer jetkvm_access jetkvm_hid_input jetkvm_memory_policy
                  lwip nvs_flash vfs webrtc_transport
)
