#include "graphics.h"

#include <stdlib.h>
#include <math.h>

/* Five columns per glyph, low bit at the top, 5x7 with a one-pixel gap. */
static const uint8_t font[59][5] = {
    ['!' - ' '] = {0x00, 0x00, 0x5f, 0x00, 0x00},
    ['-' - ' '] = {0x08, 0x08, 0x08, 0x08, 0x08},
    ['.' - ' '] = {0x00, 0x60, 0x60, 0x00, 0x00},
    ['/' - ' '] = {0x20, 0x10, 0x08, 0x04, 0x02},
    ['0' - ' '] = {0x3e, 0x51, 0x49, 0x45, 0x3e},
    ['1' - ' '] = {0x00, 0x42, 0x7f, 0x40, 0x00},
    ['2' - ' '] = {0x42, 0x61, 0x51, 0x49, 0x46},
    ['3' - ' '] = {0x21, 0x41, 0x45, 0x4b, 0x31},
    ['4' - ' '] = {0x18, 0x14, 0x12, 0x7f, 0x10},
    ['5' - ' '] = {0x27, 0x45, 0x45, 0x45, 0x39},
    ['6' - ' '] = {0x3c, 0x4a, 0x49, 0x49, 0x30},
    ['7' - ' '] = {0x01, 0x71, 0x09, 0x05, 0x03},
    ['8' - ' '] = {0x36, 0x49, 0x49, 0x49, 0x36},
    ['9' - ' '] = {0x06, 0x49, 0x49, 0x29, 0x1e},
    [':' - ' '] = {0x00, 0x36, 0x36, 0x00, 0x00},
    ['A' - ' '] = {0x7e, 0x11, 0x11, 0x11, 0x7e},
    ['B' - ' '] = {0x7f, 0x49, 0x49, 0x49, 0x36},
    ['C' - ' '] = {0x3e, 0x41, 0x41, 0x41, 0x22},
    ['D' - ' '] = {0x7f, 0x41, 0x41, 0x22, 0x1c},
    ['E' - ' '] = {0x7f, 0x49, 0x49, 0x49, 0x41},
    ['F' - ' '] = {0x7f, 0x09, 0x09, 0x09, 0x01},
    ['G' - ' '] = {0x3e, 0x41, 0x49, 0x49, 0x7a},
    ['H' - ' '] = {0x7f, 0x08, 0x08, 0x08, 0x7f},
    ['I' - ' '] = {0x00, 0x41, 0x7f, 0x41, 0x00},
    ['J' - ' '] = {0x20, 0x40, 0x41, 0x3f, 0x01},
    ['K' - ' '] = {0x7f, 0x08, 0x14, 0x22, 0x41},
    ['L' - ' '] = {0x7f, 0x40, 0x40, 0x40, 0x40},
    ['M' - ' '] = {0x7f, 0x02, 0x0c, 0x02, 0x7f},
    ['N' - ' '] = {0x7f, 0x04, 0x08, 0x10, 0x7f},
    ['O' - ' '] = {0x3e, 0x41, 0x41, 0x41, 0x3e},
    ['P' - ' '] = {0x7f, 0x09, 0x09, 0x09, 0x06},
    ['Q' - ' '] = {0x3e, 0x41, 0x51, 0x21, 0x5e},
    ['R' - ' '] = {0x7f, 0x09, 0x19, 0x29, 0x46},
    ['S' - ' '] = {0x46, 0x49, 0x49, 0x49, 0x31},
    ['T' - ' '] = {0x01, 0x01, 0x7f, 0x01, 0x01},
    ['U' - ' '] = {0x3f, 0x40, 0x40, 0x40, 0x3f},
    ['V' - ' '] = {0x1f, 0x20, 0x40, 0x20, 0x1f},
    ['W' - ' '] = {0x3f, 0x40, 0x38, 0x40, 0x3f},
    ['X' - ' '] = {0x63, 0x14, 0x08, 0x14, 0x63},
    ['Y' - ' '] = {0x07, 0x08, 0x70, 0x08, 0x07},
    ['Z' - ' '] = {0x61, 0x51, 0x49, 0x45, 0x43}
};

void graphics_clear(canvas_t *canvas, uint16_t color)
{
    for (unsigned i = 0; i < DISPLAY_PIXELS; ++i) {
        canvas->pixels[i] = color;
    }
}

void graphics_pixel(canvas_t *canvas, int x, int y, uint16_t color)
{
    if ((unsigned)x < DISPLAY_WIDTH && (unsigned)y < DISPLAY_HEIGHT) {
        canvas->pixels[y * DISPLAY_WIDTH + x] = color;
    }
}

void graphics_rect(canvas_t *canvas, int x, int y, int width, int height, uint16_t color)
{
    int right = x + width;
    int bottom = y + height;
    if (right > DISPLAY_WIDTH) { right = DISPLAY_WIDTH; }
    if (bottom > DISPLAY_HEIGHT) { bottom = DISPLAY_HEIGHT; }
    if (x < 0) { x = 0; }
    if (y < 0) { y = 0; }
    for (int row = y; row < bottom; ++row) {
        for (int col = x; col < right; ++col) {
            canvas->pixels[row * DISPLAY_WIDTH + col] = color;
        }
    }
}

static unsigned outcode(int x, int y)
{
    return (x < 0 ? 1U : 0U) | (x >= DISPLAY_WIDTH ? 2U : 0U) |
           (y < 0 ? 4U : 0U) | (y >= DISPLAY_HEIGHT ? 8U : 0U);
}

void graphics_line(canvas_t *canvas, int x0, int y0, int x1, int y1, uint16_t color)
{
    /* Clip before rasterizing: projected stars can be far outside the screen. */
    while (1) {
        const unsigned c0 = outcode(x0, y0);
        const unsigned c1 = outcode(x1, y1);
        if ((c0 | c1) == 0U) { break; }
        if ((c0 & c1) != 0U) { return; }
        const unsigned code = c0 != 0U ? c0 : c1;
        int x, y;
        if ((code & (4U | 8U)) != 0U) {
            y = (code & 4U) != 0U ? 0 : DISPLAY_HEIGHT - 1;
            x = x0 + (int)((int64_t)(x1 - x0) * (y - y0) / (y1 - y0));
        } else {
            x = (code & 1U) != 0U ? 0 : DISPLAY_WIDTH - 1;
            y = y0 + (int)((int64_t)(y1 - y0) * (x - x0) / (x1 - x0));
        }
        if (code == c0) { x0 = x; y0 = y; }
        else { x1 = x; y1 = y; }
    }
    const int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    const int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    while (1) {
        graphics_pixel(canvas, x0, y0, color);
        if (x0 == x1 && y0 == y1) { break; }
        const int twice = 2 * error;
        if (twice >= dy) { error += dy; x0 += sx; }
        if (twice <= dx) { error += dx; y0 += sy; }
    }
}

static void blend_pixel(canvas_t *canvas, int x, int y, uint16_t color, float coverage)
{
    if ((unsigned)x >= DISPLAY_WIDTH || (unsigned)y >= DISPLAY_HEIGHT || coverage <= 0.0f) {
        return;
    }
    if (coverage >= 1.0f) { graphics_pixel(canvas, x, y, color); return; }
    const unsigned alpha = (unsigned)(coverage * 256.0f);
    const uint16_t old = canvas->pixels[y * DISPLAY_WIDTH + x];
    const unsigned r = (((old >> 11) * (256U - alpha)) + ((color >> 11) * alpha) + 128U) >> 8;
    const unsigned g = ((((old >> 5) & 63U) * (256U - alpha)) +
                        (((color >> 5) & 63U) * alpha) + 128U) >> 8;
    const unsigned b = (((old & 31U) * (256U - alpha)) + ((color & 31U) * alpha) + 128U) >> 8;
    canvas->pixels[y * DISPLAY_WIDTH + x] = (uint16_t)((r << 11) | (g << 5) | b);
}

void graphics_point_aa(canvas_t *canvas, float x, float y, uint16_t color)
{
    if (!isfinite(x) || !isfinite(y) || x < -1.0f || y < -1.0f ||
        x >= DISPLAY_WIDTH || y >= DISPLAY_HEIGHT) { return; }
    const int ix = (int)floorf(x), iy = (int)floorf(y);
    const float fx = x - (float)ix, fy = y - (float)iy;
    blend_pixel(canvas, ix, iy, color, (1.0f - fx) * (1.0f - fy));
    blend_pixel(canvas, ix + 1, iy, color, fx * (1.0f - fy));
    blend_pixel(canvas, ix, iy + 1, color, (1.0f - fx) * fy);
    blend_pixel(canvas, ix + 1, iy + 1, color, fx * fy);
}

void graphics_line_aa(canvas_t *canvas, float x0, float y0, float x1, float y1, uint16_t color)
{
    if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1)) { return; }
    const bool steep = fabsf(y1 - y0) > fabsf(x1 - x0);
    float swap;
    if (steep) {
        swap = x0; x0 = y0; y0 = swap;
        swap = x1; x1 = y1; y1 = swap;
    }
    if (x0 > x1) {
        swap = x0; x0 = x1; x1 = swap;
        swap = y0; y0 = y1; y1 = swap;
    }
    const float dx = x1 - x0;
    if (dx < 0.001f) {
        graphics_point_aa(canvas, steep ? y0 : x0, steep ? x0 : y0, color);
        return;
    }
    const int limit = steep ? DISPLAY_HEIGHT : DISPLAY_WIDTH;
    if (x1 < -0.5f || x0 > (float)limit - 0.5f) { return; }
    /* Clamp before converting to integer: offscreen projections stay bounded. */
    const int first = (int)floorf(fmaxf(0.0f, x0));
    const int last = (int)ceilf(fminf((float)(limit - 1), x1));
    const float gradient = (y1 - y0) / dx;
    for (int x = first; x <= last; ++x) {
        const float cover = fminf((float)x + 0.5f, x1) - fmaxf((float)x - 0.5f, x0);
        const float y = y0 + gradient * ((float)x - x0);
        const int other_limit = steep ? DISPLAY_WIDTH : DISPLAY_HEIGHT;
        if (cover <= 0.0f || !isfinite(y) || y < -1.0f || y >= (float)other_limit) { continue; }
        const int iy = (int)floorf(y);
        const float fraction = y - (float)iy;
        blend_pixel(canvas, steep ? iy : x, steep ? x : iy, color, cover * (1.0f - fraction));
        blend_pixel(canvas, steep ? iy + 1 : x, steep ? x : iy + 1, color, cover * fraction);
    }
}

static const uint8_t *glyph(char character)
{
    unsigned ch = (unsigned char)character;
    if (ch >= 'a' && ch <= 'z') { ch -= 'a' - 'A'; }
    if (ch < ' ' || ch > 'Z') { ch = ' '; }
    return font[ch - ' '];
}

void graphics_text(canvas_t *canvas, int x, int y, const char *text, uint16_t color)
{
    for (; *text != '\0'; ++text, x += 6) {
        const uint8_t *columns = glyph(*text);
        for (int col = 0; col < 5; ++col) {
            const uint8_t bits = columns[col];
            for (int row = 0; row < 7; ++row) {
                if ((bits & (1U << row)) != 0U) {
                    graphics_pixel(canvas, x + col, y + row, color);
                }
            }
        }
    }
}

#ifdef LCD_TACHOMETER_RGB666
void graphics_text_rgb666(display_rgb666_t *pixels, int x, int y, const char *text,
                          display_rgb666_t color)
{
    for (; *text != '\0'; ++text, x += 6) {
        const uint8_t *columns = glyph(*text);
        for (int col = 0; col < 5; ++col) {
            const int px = x + col;
            if ((unsigned)px >= DISPLAY_WIDTH) { continue; }
            for (int row = 0; row < 7; ++row) {
                const int py = y + row;
                if ((unsigned)py < DISPLAY_HEIGHT && (columns[col] & (1U << row)) != 0U) {
                    pixels[py * DISPLAY_WIDTH + px] = color;
                }
            }
        }
    }
}
#endif
