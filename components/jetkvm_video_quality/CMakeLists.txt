set(srcs "jetkvm_video_quality.c")
if(CONFIG_JETKVM_VIDEO_TUNING)
    list(APPEND srcs "jetkvm_video_tuning.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include")

target_compile_options(${COMPONENT_LIB} PRIVATE -Werror)
