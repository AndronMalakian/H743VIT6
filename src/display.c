#include "display.h"
#include "lcd_bus.h"
#include "board.h"

#include <stddef.h>

/* The controller has larger GRAM than the visible panel; portrait
 * orientations swap both dimensions and offsets.
 * MADCTL: MY bit7, MX bit6, MV bit5, ML bit4, BGR bit3.
 */
static const struct {
    uint8_t madctl;
    uint8_t width, height;
    uint8_t x_offset, y_offset;
} orientations[] = {
#ifdef LCD_EXTERNAL
    /* WeAct 1.8-inch, RGB order, with the 2x1 portrait GRAM origin. */
    [DISPLAY_ORIENTATION_0]   = {0x60, 160, 128, 1, 2},
    [DISPLAY_ORIENTATION_90]  = {0xc0, 128, 160, 2, 1},
    [DISPLAY_ORIENTATION_180] = {0xa0, 160, 128, 1, 2},
    [DISPLAY_ORIENTATION_270] = {0x00, 128, 160, 2, 1}
#else
    /* WeAct 0.96-inch HannStar. */
    [DISPLAY_ORIENTATION_0]   = {0x78, 160,  80,  1, 26},
    [DISPLAY_ORIENTATION_90]  = {0xd8,  80, 160, 26,  1},
    [DISPLAY_ORIENTATION_180] = {0xb8, 160,  80,  1, 26},
    [DISPLAY_ORIENTATION_270] = {0x18,  80, 160, 26,  1}
#endif
};

#ifdef LCD_EXTERNAL
static display_orientation_t current_orientation = DISPLAY_ORIENTATION_0;
#else
static display_orientation_t current_orientation = DISPLAY_ORIENTATION_180;
#endif
enum { FORMAT_RGB565 = 0x05, FORMAT_RGB666 = 0x06 };
static uint8_t pixel_format;

static bool set_pixel_format(uint8_t format)
{
    if (pixel_format == format) { return true; }
    if (!lcd_bus_command(0x3a, &format, 1)) { return false; }
    pixel_format = format;
    return true;
}

void display_backlight(bool enabled)
{
    lcd_bus_backlight(enabled);
}

bool display_set_orientation(display_orientation_t orientation)
{
    if ((unsigned)orientation >= sizeof(orientations) / sizeof(orientations[0])) {
        return false;
    }
    if (!lcd_bus_command(0x36, &orientations[orientation].madctl, 1)) {
        return false;
    }
    current_orientation = orientation;
    return true;
}

display_orientation_t display_get_orientation(void)
{
    return current_orientation;
}

unsigned display_width(void)
{
    return orientations[current_orientation].width;
}

unsigned display_height(void)
{
    return orientations[current_orientation].height;
}

bool display_init(void)
{
    pixel_format = 0;
    lcd_bus_init();
    display_backlight(false);
    if (!lcd_bus_command(0x01, NULL, 0)) { /* Software reset. */
        return false;
    }
    board_delay_ms(150);
    if (!lcd_bus_command(0x11, NULL, 0)) { /* Sleep out. */
        return false;
    }
    board_delay_ms(120);

    /* Common ST7735 power, frame rate and gamma settings from WeAct. */
    static const struct {
        uint8_t command;
        uint8_t length;
        uint8_t data[16];
    } init[] = {
        {0xb1, 3, {0x01, 0x2c, 0x2d}},
        {0xb2, 3, {0x01, 0x2c, 0x2d}},
        {0xb3, 6, {0x01, 0x2c, 0x2d, 0x01, 0x2c, 0x2d}},
        {0xb4, 1, {0x07}},
        {0xc0, 3, {0xa2, 0x02, 0x84}},
        {0xc1, 1, {0xc5}},
        {0xc2, 2, {0x0a, 0x00}},
        {0xc3, 2, {0x8a, 0x2a}},
        {0xc4, 2, {0x8a, 0xee}},
        {0xc5, 1, {0x0e}},
        {0xe0, 16, {0x02, 0x1c, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2d,
                    0x29, 0x25, 0x2b, 0x39, 0x00, 0x01, 0x03, 0x10}},
        {0xe1, 16, {0x03, 0x1d, 0x07, 0x06, 0x2e, 0x2c, 0x29, 0x2d,
                    0x2e, 0x2e, 0x37, 0x3f, 0x00, 0x00, 0x02, 0x10}},
        {0x3a, 1, {FORMAT_RGB565}},
#ifdef LCD_EXTERNAL
        {0x20, 0, {0}},    /* Inversion off. */
#else
        {0x21, 0, {0}},    /* Inversion on for HannStar. */
#endif
        {0x13, 0, {0}},    /* Normal mode. */
        {0x29, 0, {0}}     /* Display on; enable backlight after first frame. */
    };
    for (unsigned i = 0; i < sizeof(init) / sizeof(init[0]); ++i) {
        if (!lcd_bus_command(init[i].command, init[i].data, init[i].length)) {
            return false;
        }
    }
    pixel_format = FORMAT_RGB565;
    if (!display_set_orientation(current_orientation)) {
        return false;
    }
    board_delay_ms(20);
    return true;
}

static bool set_window(unsigned x, unsigned y, unsigned width, unsigned height)
{
    x += orientations[current_orientation].x_offset;
    y += orientations[current_orientation].y_offset;
    const uint8_t columns[] = {0, (uint8_t)x, 0, (uint8_t)(x + width - 1)};
    const uint8_t rows[] = {0, (uint8_t)y, 0, (uint8_t)(y + height - 1)};
    return lcd_bus_command(0x2a, columns, sizeof(columns)) &&
           lcd_bus_command(0x2b, rows, sizeof(rows)) &&
           lcd_bus_command(0x2c, NULL, 0);
}

bool display_present(const uint16_t pixels[DISPLAY_PIXELS])
{
    return pixels != NULL && set_pixel_format(FORMAT_RGB565) &&
           set_window(0, 0, display_width(), display_height()) &&
           lcd_bus_pixels(pixels, DISPLAY_PIXELS);
}

bool display_present_async(const uint16_t pixels[DISPLAY_PIXELS])
{
    return display_present_region_async(0, 0, display_width(), display_height(), pixels);
}

#ifdef LCD_EXTERNAL
bool display_present_rgb666_async(const display_rgb666_t pixels[DISPLAY_PIXELS])
{
    _Static_assert(sizeof(display_rgb666_t) == 3U, "RGB666 must be packed");
    _Static_assert(DISPLAY_PIXELS * sizeof(*pixels) <= UINT16_MAX, "SPI count must fit");
    return pixels != NULL && set_pixel_format(FORMAT_RGB666) &&
           set_window(0, 0, display_width(), display_height()) &&
           lcd_bus_pixel_bytes_async(pixels, DISPLAY_PIXELS * sizeof(*pixels));
}
#endif

bool display_present_region_async(unsigned x, unsigned y, unsigned width,
                                  unsigned height, const uint16_t *pixels)
{
    const unsigned screen_width = display_width(), screen_height = display_height();
    if (pixels == NULL || width == 0 || height == 0 ||
        width > screen_width || height > screen_height ||
        x > screen_width - width || y > screen_height - height) {
        return false;
    }
    return set_pixel_format(FORMAT_RGB565) && set_window(x, y, width, height) &&
           lcd_bus_pixels_async(pixels, width * height);
}

bool display_wait(void)
{
    return lcd_bus_wait();
}
