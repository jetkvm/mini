idf_component_register(
    SRCS "jetkvm_ethernet_stats.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_netif
    PRIV_REQUIRES esp_eth esp_timer freertos soc
)
