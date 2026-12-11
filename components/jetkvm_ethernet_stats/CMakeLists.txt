idf_component_register(
    SRCS "jetkvm_ethernet_stats.c" "jetkvm_ethernet_selftest.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_netif
    PRIV_REQUIRES esp_eth esp_timer esp_rom freertos heap log soc
)
