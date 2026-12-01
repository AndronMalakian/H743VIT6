#include "board.h"
#include "ili9488.h"
#include "lcd_bus.h"
#include "tachometer_demo.h"

#include <string.h>

enum {
    SCALE_NUMERATOR = 5,
    SCALE_DENOMINATOR = 2,
    GAUGE_WIDTH = DISPLAY_WIDTH * SCALE_NUMERATOR / SCALE_DENOMINATOR,
    SIDE_MARGIN = (ILI9488_WIDTH - GAUGE_WIDTH) / 2,
    STRIP_ROWS = 24
};

static tachometer_pixel_t frame[DISPLAY_PIXELS];
static tachometer_pixel_t strip[STRIP_ROWS][ILI9488_WIDTH]
    __attribute__((section(".framebuffers"), aligned(32)));

_Static_assert(sizeof(tachometer_pixel_t) == ILI9488_PIXEL_BYTES, "Expected packed RGB666");
_Static_assert(DISPLAY_HEIGHT * SCALE_NUMERATOR == ILI9488_HEIGHT * SCALE_DENOMINATOR,
               "The tachometer must fill the panel height");
_Static_assert(GAUGE_WIDTH + 2 * SIDE_MARGIN == ILI9488_WIDTH, "The tachometer must be centered");
_Static_assert(sizeof(strip) <= UINT16_MAX, "Strip must fit one SPI transfer");

static bool present_frame(void)
{
    for (unsigned y = 0; y < ILI9488_HEIGHT; y += STRIP_ROWS) {
        const unsigned remaining = ILI9488_HEIGHT - y;
        const unsigned rows = remaining < STRIP_ROWS ? remaining : STRIP_ROWS;
        unsigned previous_source_y = DISPLAY_HEIGHT;
        for (unsigned row = 0; row < rows; ++row) {
            const unsigned source_y = (y + row) * SCALE_DENOMINATOR / SCALE_NUMERATOR;
            if (source_y == previous_source_y) {
                memcpy(strip[row], strip[row - 1], sizeof(strip[row]));
                continue;
            }
            const tachometer_pixel_t *source = frame + source_y * DISPLAY_WIDTH;
            for (unsigned x = 0; x < GAUGE_WIDTH; ++x) {
                strip[row][SIDE_MARGIN + x] = source[x * SCALE_DENOMINATOR / SCALE_NUMERATOR];
            }
            previous_source_y = source_y;
        }
        if (!ili9488_write_rows(y, rows, strip)) {
            return false;
        }
    }
    return true;
}

int main(void)
{
    board_init();
    /* DMA SRAM is NOLOAD. Clear the side margins before transferring any strips. */
    memset(strip, 0, sizeof(strip));
    for (;;) {
        if (!ili9488_init()) {
            board_delay_ms(250);
            continue;
        }
        const uint32_t started_ms = board_millis();
        uint32_t previous_ms = started_ms, fps_since_ms = started_ms;
        uint64_t elapsed_ms = 0;
        unsigned fps = 0, frames = 0;
        for (;;) {
            const uint32_t now = board_millis();
            elapsed_ms += (uint32_t)(now - previous_ms);
            previous_ms = now;
            tachometer_demo_render(frame, elapsed_ms * 1000U, fps);
            if (!present_frame()) {
                lcd_bus_backlight(false);
                break;
            }
            lcd_bus_backlight(true);
            ++frames;
            const uint32_t completed_ms = board_millis();
            const uint32_t interval = completed_ms - fps_since_ms;
            if (interval >= 1000U) {
                fps = (frames * 1000U + interval / 2U) / interval;
                fps_since_ms = completed_ms;
                frames = 0;
            }
        }
        board_delay_ms(250);
    }
}
