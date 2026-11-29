#ifndef TACHOMETER_DEMO_H
#define TACHOMETER_DEMO_H

#include "graphics.h"

#ifdef LCD_TACHOMETER_RGB666
typedef display_rgb666_t tachometer_pixel_t;
#else
typedef uint16_t tachometer_pixel_t;
#endif

void tachometer_demo_render(tachometer_pixel_t pixels[DISPLAY_PIXELS], uint64_t elapsed_us,
                            unsigned measured_fps);

#endif
