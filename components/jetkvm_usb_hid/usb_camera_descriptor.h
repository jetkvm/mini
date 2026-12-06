#pragma once
/* One UVC function: Motion-JPEG at 1280x720, 640x480 and 640x360, at 30 or
 * 15 frames per second. The stream is isochronous because alternate setting
 * 0 of an isochronous streaming interface has no endpoint: the host selects
 * it to stop the stream, which a bulk endpoint gives no sign of. One payload
 * for each microframe at high speed, and for each frame at full speed. */
#define JETKVM_USB_CAMERA_INTERVAL_30_FPS 333333
#define JETKVM_USB_CAMERA_INTERVAL_15_FPS 666666

/* A frame descriptor with the two discrete intervals. TinyUSB answers a probe
 * with two bytes for each pixel as the largest Motion-JPEG frame, and the
 * frame descriptors say the same. */
#define JETKVM_USB_CAMERA_FRAME_LEN (TUD_VIDEO_DESC_CS_VS_FRM_MJPEG_DISC_LEN + 2 * 4)
#define JETKVM_USB_CAMERA_FRAME(index, width, height) \
 JETKVM_USB_CAMERA_FRAME_LEN, TUSB_DESC_CS_INTERFACE, VIDEO_CS_ITF_VS_FRAME_MJPEG, \
 index, 0, U16_TO_U8S_LE(width), U16_TO_U8S_LE(height), \
 U32_TO_U8S_LE((width) * (height) * 16 * 15), U32_TO_U8S_LE((width) * (height) * 16 * 30), \
 U32_TO_U8S_LE((width) * (height) * 2), \
 U32_TO_U8S_LE(JETKVM_USB_CAMERA_INTERVAL_30_FPS), 2, \
 U32_TO_U8S_LE(JETKVM_USB_CAMERA_INTERVAL_30_FPS), \
 U32_TO_U8S_LE(JETKVM_USB_CAMERA_INTERVAL_15_FPS)
#define JETKVM_USB_CAMERA_FRAME_COUNT 3

#define JETKVM_USB_CAMERA_CONTROL_LEN \
 (TUD_VIDEO_DESC_CAMERA_TERM_LEN + TUD_VIDEO_DESC_OUTPUT_TERM_LEN)
#define JETKVM_USB_CAMERA_STREAM_LEN \
 (TUD_VIDEO_DESC_CS_VS_FMT_MJPEG_LEN + \
  JETKVM_USB_CAMERA_FRAME_COUNT * JETKVM_USB_CAMERA_FRAME_LEN + \
  TUD_VIDEO_DESC_CS_VS_COLOR_MATCHING_LEN)
#define JETKVM_USB_CAMERA_DESC_LEN \
 (TUD_VIDEO_DESC_IAD_LEN + TUD_VIDEO_DESC_STD_VC_LEN + \
  (TUD_VIDEO_DESC_CS_VC_LEN + 1) + JETKVM_USB_CAMERA_CONTROL_LEN + \
  TUD_VIDEO_DESC_STD_VS_LEN + (TUD_VIDEO_DESC_CS_VS_IN_LEN + 1) + \
  JETKVM_USB_CAMERA_STREAM_LEN + TUD_VIDEO_DESC_STD_VS_LEN + 7)

#define JETKVM_USB_CAMERA_DESCRIPTOR(itf, ep, hs) \
 TUD_VIDEO_DESC_IAD(itf, 2, 0), \
 TUD_VIDEO_DESC_STD_VC(itf, 0, 0), \
 TUD_VIDEO_DESC_CS_VC(0x0150, JETKVM_USB_CAMERA_CONTROL_LEN, 27000000, (itf) + 1), \
 TUD_VIDEO_DESC_CAMERA_TERM(1, 0, 0, 0, 0, 0, 0), \
 TUD_VIDEO_DESC_OUTPUT_TERM(2, VIDEO_TT_STREAMING, 0, 1, 0), \
 TUD_VIDEO_DESC_STD_VS((itf) + 1, 0, 0, 0), \
 TUD_VIDEO_DESC_CS_VS_INPUT(1, JETKVM_USB_CAMERA_STREAM_LEN, 0x80 | (ep), 0, 2, 0, 0, 0, 0), \
 TUD_VIDEO_DESC_CS_VS_FMT_MJPEG(1, JETKVM_USB_CAMERA_FRAME_COUNT, 0, 1, 0, 0, 0, 0), \
 JETKVM_USB_CAMERA_FRAME(1, 1280, 720), \
 JETKVM_USB_CAMERA_FRAME(2, 640, 480), \
 JETKVM_USB_CAMERA_FRAME(3, 640, 360), \
 TUD_VIDEO_DESC_CS_VS_COLOR_MATCHING(VIDEO_COLOR_PRIMARIES_BT709, VIDEO_COLOR_XFER_CH_BT709, VIDEO_COLOR_COEF_SMPTE170M), \
 TUD_VIDEO_DESC_STD_VS((itf) + 1, 1, 1, 0), \
 TUD_VIDEO_DESC_EP_ISO(0x80 | (ep), (hs) ? 1024 : 1023, 1)
