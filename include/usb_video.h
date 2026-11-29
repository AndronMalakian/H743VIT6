#ifndef USB_VIDEO_H
#define USB_VIDEO_H

#include "display.h"

bool usb_video_init(void);
bool usb_video_ready(void);
bool usb_video_play(uint16_t buffer[DISPLAY_PIXELS]);

#endif
