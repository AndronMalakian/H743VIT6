#ifndef GRAPHICS_H
#define GRAPHICS_H

#include "display.h"

typedef struct {
    uint16_t *pixels;
} canvas_t;

static inline uint16_t rgb565(uint8_t red, uint8_t green, uint8_t blue)
{
    return (uint16_t)(((uint16_t)(red & 0xf8U) << 8) |
                      ((uint16_t)(green & 0xfcU) << 3) | (blue >> 3));
}

void graphics_clear(canvas_t *canvas, uint16_t color);
void graphics_pixel(canvas_t *canvas, int x, int y, uint16_t color);
void graphics_rect(canvas_t *canvas, int x, int y, int width, int height, uint16_t color);
void graphics_line(canvas_t *canvas, int x0, int y0, int x1, int y1, uint16_t color);
/* Subpixel coordinates, coverage blended into the existing RGB565 image. */
void graphics_point_aa(canvas_t *canvas, float x, float y, uint16_t color);
void graphics_line_aa(canvas_t *canvas, float x0, float y0, float x1, float y1, uint16_t color);
void graphics_text(canvas_t *canvas, int x, int y, const char *text, uint16_t color);
#ifdef LCD_TACHOMETER_RGB666
void graphics_text_rgb666(display_rgb666_t *pixels, int x, int y, const char *text,
                          display_rgb666_t color);
#endif

#endif
