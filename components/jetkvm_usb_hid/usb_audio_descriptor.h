#pragma once
/* One UAC2 function: the audio control interface, then one streaming
 * interface for each stream that the configuration has.
 *
 * Speaker: fixed 48 kHz clock synchronized to SOF; host volume remains in
 * software. Poll every microframe at HS (six stereo samples). The pinned DWC2
 * driver arms the next microframe parity, so an eight-microframe interval can
 * miss every host OUT packet after the initial activation.
 *
 * Microphone: 48 kHz mono from the browser's clock, which is not the host's.
 * The endpoint is asynchronous: the device sets the pace with the number of
 * samples in each packet, one more or less than the nominal six (HS) or
 * 48 (FS). */
#define JETKVM_USB_AUDIO_SPEAKER_CLOCK 4
#define JETKVM_USB_AUDIO_MICROPHONE_CLOCK 5

#define JETKVM_USB_AUDIO_HEADER_LEN \
 (TUD_AUDIO_DESC_IAD_LEN + TUD_AUDIO_DESC_STD_AC_LEN + TUD_AUDIO_DESC_CS_AC_LEN)
#define JETKVM_USB_AUDIO_ENTITIES_LEN \
 (TUD_AUDIO_DESC_CLK_SRC_LEN + TUD_AUDIO_DESC_INPUT_TERM_LEN + TUD_AUDIO_DESC_OUTPUT_TERM_LEN)
#define JETKVM_USB_AUDIO_STREAM_LEN \
 (2 * TUD_AUDIO_DESC_STD_AS_INT_LEN + TUD_AUDIO_DESC_CS_AS_INT_LEN + \
  TUD_AUDIO_DESC_TYPE_I_FORMAT_LEN + TUD_AUDIO_DESC_STD_AS_ISO_EP_LEN + \
  TUD_AUDIO_DESC_CS_AS_ISO_EP_LEN)
/* The function with `streams` streams. */
#define JETKVM_USB_AUDIO_DESC_LEN(streams) \
 (JETKVM_USB_AUDIO_HEADER_LEN + \
  (streams) * (JETKVM_USB_AUDIO_ENTITIES_LEN + JETKVM_USB_AUDIO_STREAM_LEN))

#define JETKVM_USB_AUDIO_HEADER(itf, streams, category) \
 TUD_AUDIO_DESC_IAD(itf, 1 + (streams), 0), \
 TUD_AUDIO_DESC_STD_AC(itf, 0, 0), \
 TUD_AUDIO_DESC_CS_AC(0x0200, category, (streams) * JETKVM_USB_AUDIO_ENTITIES_LEN, 0)

#define JETKVM_USB_AUDIO_SPEAKER_ENTITIES \
 TUD_AUDIO_DESC_CLK_SRC(JETKVM_USB_AUDIO_SPEAKER_CLOCK, 5, AUDIO_CTRL_R, 1, 0), \
 TUD_AUDIO_DESC_INPUT_TERM(1, AUDIO_TERM_TYPE_USB_STREAMING, 0, JETKVM_USB_AUDIO_SPEAKER_CLOCK, 2, 3, 0, 0, 0), \
 TUD_AUDIO_DESC_OUTPUT_TERM(3, AUDIO_TERM_TYPE_OUT_DESKTOP_SPEAKER, 0, 1, JETKVM_USB_AUDIO_SPEAKER_CLOCK, 0, 0)

#define JETKVM_USB_AUDIO_SPEAKER_STREAM(itf, ep, hs) \
 TUD_AUDIO_DESC_STD_AS_INT(itf, 0, 0, 0), \
 TUD_AUDIO_DESC_STD_AS_INT(itf, 1, 1, 0), \
 TUD_AUDIO_DESC_CS_AS_INT(1, 0, AUDIO_FORMAT_TYPE_I, AUDIO_DATA_FORMAT_TYPE_I_PCM, 2, 3, 0), \
 TUD_AUDIO_DESC_TYPE_I_FORMAT(2, 16), \
 TUD_AUDIO_DESC_STD_AS_ISO_EP(ep, TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_SYNCHRONOUS, (hs) ? 28 : 196, 1), \
 TUD_AUDIO_DESC_CS_AS_ISO_EP(AUDIO_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, 0, 0, 0)

/* The clock is internal and fixed, and not synchronized to SOF. */
#define JETKVM_USB_AUDIO_MICROPHONE_ENTITIES \
 TUD_AUDIO_DESC_CLK_SRC(JETKVM_USB_AUDIO_MICROPHONE_CLOCK, 1, AUDIO_CTRL_R, 6, 0), \
 TUD_AUDIO_DESC_INPUT_TERM(6, AUDIO_TERM_TYPE_IN_GENERIC_MIC, 0, JETKVM_USB_AUDIO_MICROPHONE_CLOCK, 1, 0, 0, 0, 0), \
 TUD_AUDIO_DESC_OUTPUT_TERM(7, AUDIO_TERM_TYPE_USB_STREAMING, 0, 6, JETKVM_USB_AUDIO_MICROPHONE_CLOCK, 0, 0)

#define JETKVM_USB_AUDIO_MICROPHONE_STREAM(itf, ep, hs) \
 TUD_AUDIO_DESC_STD_AS_INT(itf, 0, 0, 0), \
 TUD_AUDIO_DESC_STD_AS_INT(itf, 1, 1, 0), \
 TUD_AUDIO_DESC_CS_AS_INT(7, 0, AUDIO_FORMAT_TYPE_I, AUDIO_DATA_FORMAT_TYPE_I_PCM, 1, 0, 0), \
 TUD_AUDIO_DESC_TYPE_I_FORMAT(2, 16), \
 TUD_AUDIO_DESC_STD_AS_ISO_EP(0x80 | (ep), TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_ASYNCHRONOUS, (hs) ? 14 : 98, 1), \
 TUD_AUDIO_DESC_CS_AS_ISO_EP(AUDIO_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, 0, 0, 0)
