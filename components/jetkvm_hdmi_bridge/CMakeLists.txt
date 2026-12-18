# HDMI -> MIPI-CSI bridge driver: TC358743 or LT7911EXS, told apart at start
# by the I2C address the bridge answers at.
set(_jetkvm_bridge_embed_files)
if(CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_EMBED_FIRMWARE)
    # One image per input variant; the symbol name follows the file name.
    if(CONFIG_JETKVM_HDMI_BRIDGE_LT7911EXS_INPUT_TYPEC)
        list(APPEND _jetkvm_bridge_embed_files "firmware/lt7911exs_typec.bin")
    else()
        list(APPEND _jetkvm_bridge_embed_files "firmware/lt7911exs_hdmi.bin")
    endif()
endif()

idf_component_register(
    SRCS "jetkvm_hdmi_bridge.c" "lt7911exs.c" "lt7911exs_typec.c" "lt7911exs_hdmi.c" "lt7911exs_flash.c"
    EMBED_FILES ${_jetkvm_bridge_embed_files}
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2c esp_driver_isp esp_driver_cam jetkvm_settings
    PRIV_REQUIRES esp_driver_gpio esp_hw_support soc esp_rom esp_timer nvs_flash
)
