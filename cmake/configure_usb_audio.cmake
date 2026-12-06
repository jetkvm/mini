# One UAC2 function with up to two streams; the descriptor says which of them
# a configuration has (patches/tinyusb-0.19.0-audio-length-from-descriptor.patch).
#
# Speaker: 48 kHz, stereo, 16-bit, host to device. It follows the USB SOF
# clock; there is no independent DAC clock and therefore no feedback endpoint.
#
# Microphone: 48 kHz, mono, 16-bit, device to host. Its clock is the
# browser's, so the endpoint is asynchronous and jetkvm_microphone sets the
# number of samples in each packet itself: TinyUSB's flow control is off, and
# the software FIFO holds one packet (at most 49 samples at full speed).
add_compile_definitions(
    CFG_TUD_AUDIO=1
    CFG_TUD_AUDIO_FUNC_1_CTRL_BUF_SZ=64
    CFG_TUD_AUDIO_FUNC_1_MAX_SAMPLE_RATE=48000
    CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX=2
    CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_RX=2
    CFG_TUD_AUDIO_FUNC_1_RESOLUTION_RX=16
    CFG_TUD_AUDIO_ENABLE_EP_OUT=1
    CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX=196
    CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ=8192
    CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_TX=1
    CFG_TUD_AUDIO_FUNC_1_N_BYTES_PER_SAMPLE_TX=2
    CFG_TUD_AUDIO_FUNC_1_RESOLUTION_TX=16
    CFG_TUD_AUDIO_ENABLE_EP_IN=1
    CFG_TUD_AUDIO_EP_IN_FLOW_CONTROL=0
    CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX=98
    CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ=128)
