set(srcs)
if(CONFIG_JETKVM_MEMORY_OWNERS)
    list(APPEND srcs "jetkvm_memory_owners.c" "memory_owners_table.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES espressif__cjson esp_hw_support freertos heap spi_flash
)

if(CONFIG_JETKVM_MEMORY_OWNERS)
    target_link_libraries(${COMPONENT_LIB} INTERFACE
        "-Wl,--wrap=heap_caps_free" "-Wl,--wrap=heap_caps_realloc_base")
endif()
