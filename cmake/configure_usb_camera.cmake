# One UVC function with one MJPEG stream over an isochronous endpoint. A
# payload is at most 1023 bytes: the largest full-speed isochronous packet,
# and one byte less than the high-speed endpoint's packet.
add_compile_definitions(
    CFG_TUD_VIDEO=1
    CFG_TUD_VIDEO_STREAMING=1
    CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE=1023)
