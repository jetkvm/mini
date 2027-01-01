idf_component_register(
    SRCS "jetkvm_control.c"
         "jetkvm_hidrpc.c"
         "rpc_video.c"
         "rpc_network.c"
         "rpc_display_settings.c"
         "rpc_system.c"
         "rpc_ota.c"
         "rpc_tls.c"
         "rpc_extra_hostnames.c"
         "rpc_session_timeout.c"
         "rpc_vnc.c"
         "rpc_tailscale.c"
         "rpc_wireguard.c"
         "rpc_local_access.c"
         "rpc_mqtt.c"
         "rpc_macros.c"
         "keyboard_macro_hid.c"
         "keyboard_layouts.c"
         "rpc_wol.c"
         "rpc_usb.c"
         "rpc_virtual_media.c"
         "rpc_os_services.c"
         "rpc_api_access.c"
    INCLUDE_DIRS "include"
    REQUIRES espressif__cjson
    PRIV_REQUIRES jetkvm_virtual_media
)

set(_keyboard_layouts_table "${CMAKE_CURRENT_BINARY_DIR}/keyboard_layouts_table.h")
file(GLOB_RECURSE _keyboard_layout_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/keyboard_layouts/*.json")
add_custom_command(
    OUTPUT "${_keyboard_layouts_table}"
    COMMAND "${PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/../../tools/keyboard_layouts/generate.py"
            --output "${_keyboard_layouts_table}"
    MAIN_DEPENDENCY "${CMAKE_CURRENT_LIST_DIR}/../../tools/keyboard_layouts/generate.py"
    DEPENDS ${_keyboard_layout_files}
            "${CMAKE_CURRENT_LIST_DIR}/keyboard_key_names.inc"
            "${CMAKE_CURRENT_LIST_DIR}/keyboard_key_codes.inc"
    COMMENT "Generating the keyboard layout tables"
    VERBATIM)
target_sources(${COMPONENT_LIB} PRIVATE "${_keyboard_layouts_table}")
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
