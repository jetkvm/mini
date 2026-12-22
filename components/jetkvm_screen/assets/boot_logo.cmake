set(boot_logo_source "${CMAKE_CURRENT_LIST_DIR}/../ui/images/ui_image_boot_logo_2.c")
set(boot_logo_script "${CMAKE_CURRENT_LIST_DIR}/index_boot_logo.py")
set(boot_logo_output "${CMAKE_CURRENT_BINARY_DIR}/boot_logo_i8.c")
add_custom_command(
    OUTPUT "${boot_logo_output}"
    COMMAND "${PYTHON}" "${boot_logo_script}" "${boot_logo_source}" "${boot_logo_output}"
    DEPENDS "${boot_logo_source}" "${boot_logo_script}"
    VERBATIM)
