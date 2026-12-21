idf_component_register(
    SRCS "wireguard.c" "wireguard_config.c" "wireguard_tunnel.c"
    INCLUDE_DIRS "include"
    REQUIRES control_protocol esp_common
    PRIV_REQUIRES wireguard_lwip esp_timer freertos nvs_flash lwip
)

# Datagrams that the device sends without a source address find the tunnel
# through the routing hook of ESP-IDF's lwIP (wireguard_tunnel.c). GNU ld sends
# each call of the hook here, and -u keeps the function in the link although no
# source names it.
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=ip4_route_src_hook" "-Wl,-u,__wrap_ip4_route_src_hook")
