#include "board.h"
#include "ili9488.h"
#include "lcd_bus.h"

enum { STRIP_ROWS = 8 };

static uint8_t strip[STRIP_ROWS][ILI9488_WIDTH][ILI9488_PIXEL_BYTES]
    __attribute__((section(".framebuffers"), aligned(32)));

_Static_assert(ILI9488_HEIGHT % STRIP_ROWS == 0, "Test strips must cover the screen");

static bool draw_color_bars(void)
{
    static const uint8_t colors[][ILI9488_PIXEL_BYTES] = {
        {252, 0, 0}, {0, 252, 0}, {0, 0, 252}, {0, 252, 252},
        {252, 0, 252}, {252, 252, 0}, {0, 0, 0}, {252, 252, 252},
    };
    const unsigned color_count = sizeof(colors) / sizeof(colors[0]);

    for (unsigned y = 0; y < ILI9488_HEIGHT; y += STRIP_ROWS) {
        for (unsigned row = 0; row < STRIP_ROWS; ++row) {
            for (unsigned x = 0; x < ILI9488_WIDTH; ++x) {
                const bool edge = x == 0 || x == ILI9488_WIDTH - 1 || y + row == 0 ||
                                  y + row == ILI9488_HEIGHT - 1;
                const uint8_t *color = colors[edge ? color_count - 1 : x * color_count / ILI9488_WIDTH];
                for (unsigned channel = 0; channel < ILI9488_PIXEL_BYTES; ++channel) {
                    strip[row][x][channel] = color[channel];
                }
            }
        }
        if (!ili9488_write_rows(y, STRIP_ROWS, strip)) {
            return false;
        }
    }
    return true;
}

int main(void)
{
    board_init();
    while (!ili9488_init() || !draw_color_bars()) {
        board_delay_ms(250);
    }
    lcd_bus_backlight(true);
    for (;;) {
        __asm__ volatile ("wfi");
    }
}
