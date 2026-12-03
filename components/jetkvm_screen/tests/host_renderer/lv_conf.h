#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_COLOR_DEPTH 16
#define LV_USE_OS LV_OS_NONE
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB
#define LV_USE_LOG 0
/* The button strip draws its icons in this font, as the sdkconfig defaults of
 * both boards set it. */
#define LV_FONT_MONTSERRAT_16 1
/* As sdkconfig.wifi.defaults: the QR code of the access point. */
#define LV_USE_QRCODE 1

#endif
