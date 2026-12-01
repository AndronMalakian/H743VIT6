#include "board.h"
#include "ili9488.h"
#include "lcd_bus.h"

#include <stddef.h>

bool ili9488_init(void)
{
    /* LCDWiki MSP3520 ILI9488 settings, with landscape MADCTL and RGB666. */
    static const struct {
        uint8_t command, length;
        uint8_t data[15];
    } settings[] = {
        {0x3a, 1, {0x66}},
        {0xf7, 4, {0xa9, 0x51, 0x2c, 0x82}},
        {0xc0, 2, {0x11, 0x09}},
        {0xc1, 1, {0x41}},
        {0xc5, 3, {0x00, 0x0a, 0x80}},
        {0xb1, 2, {0xb0, 0x11}},
        {0xb4, 1, {0x02}},
        {0xb6, 2, {0x02, 0x22}},
        {0xb7, 1, {0xc6}},
        {0xbe, 2, {0x00, 0x04}},
        {0xe9, 1, {0x00}},
        {0x36, 1, {0x68}},
        {0xe0, 15, {0x00, 0x07, 0x10, 0x09, 0x17, 0x0b, 0x41, 0x89,
                    0x4b, 0x0a, 0x0c, 0x0e, 0x18, 0x1b, 0x0f}},
        {0xe1, 15, {0x00, 0x17, 0x1a, 0x04, 0x0e, 0x06, 0x2f, 0x45,
                    0x43, 0x02, 0x0a, 0x09, 0x32, 0x36, 0x0f}},
        {0x11, 0, {0}},
    };

    lcd_bus_init();
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i) {
        if (!lcd_bus_command(settings[i].command, settings[i].data, settings[i].length)) {
            return false;
        }
    }
    board_delay_ms(120);
    return lcd_bus_command(0x29, NULL, 0);
}

bool ili9488_write_rows(unsigned y, unsigned rows, const void *pixels)
{
    return ili9488_write_region(0, y, ILI9488_WIDTH, rows, pixels);
}

bool ili9488_write_region(unsigned x, unsigned y, unsigned width, unsigned height,
                          const void *pixels)
{
    return ili9488_write_region_async(x, y, width, height, pixels) && lcd_bus_wait();
}

bool ili9488_write_region_async(unsigned x, unsigned y, unsigned width, unsigned height,
                                const void *pixels)
{
    if (pixels == NULL || x >= ILI9488_WIDTH || y >= ILI9488_HEIGHT ||
        width == 0 || height == 0 || width > ILI9488_WIDTH - x || height > ILI9488_HEIGHT - y ||
        width * height > UINT16_MAX / ILI9488_PIXEL_BYTES) {
        return false;
    }
    const unsigned right = x + width - 1, bottom = y + height - 1;
    const uint8_t columns[] = {x >> 8, (uint8_t)x, right >> 8, (uint8_t)right};
    const uint8_t pages[] = {y >> 8, (uint8_t)y, bottom >> 8, (uint8_t)bottom};
    return lcd_bus_command(0x2a, columns, sizeof(columns)) &&
           lcd_bus_command(0x2b, pages, sizeof(pages)) &&
           lcd_bus_command(0x2c, NULL, 0) &&
           lcd_bus_pixel_bytes_async(pixels, width * height * ILI9488_PIXEL_BYTES);
}
