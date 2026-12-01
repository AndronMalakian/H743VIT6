#include "animation.h"
#include "board.h"
#include "ili9488.h"
#include "lcd_bus.h"

#include <string.h>

enum { SCALE = 3, BORDER_ROWS = 1, STRIP_ROWS = 24 };

static uint16_t frame[DISPLAY_PIXELS];
static uint8_t strip[STRIP_ROWS][ILI9488_WIDTH][ILI9488_PIXEL_BYTES]
    __attribute__((section(".framebuffers"), aligned(32)));

_Static_assert(DISPLAY_WIDTH * SCALE == ILI9488_WIDTH, "Canvas must cover the panel width");
_Static_assert(DISPLAY_HEIGHT * SCALE + 2 * BORDER_ROWS == ILI9488_HEIGHT,
               "Canvas and border must cover the panel height");
_Static_assert(sizeof(strip) <= UINT16_MAX, "Strip must fit one SPI transfer");

static unsigned scene;
static bool button_reading, button_stable;
static uint32_t button_changed_ms;

static void poll_button(void)
{
    const uint32_t now = board_millis();
    const bool reading = board_button_pressed();
    if (reading != button_reading) {
        button_reading = reading;
        button_changed_ms = now;
    }
    if (reading != button_stable && (uint32_t)(now - button_changed_ms) >= 40U) {
        button_stable = reading;
        if (reading) {
            scene ^= 1U;
        }
    }
}

static void scale_row(unsigned output_row, unsigned panel_y)
{
    if (panel_y < BORDER_ROWS || panel_y >= ILI9488_HEIGHT - BORDER_ROWS) {
        memset(strip[output_row], 0, sizeof(strip[output_row]));
        return;
    }
    if (output_row != 0 && (panel_y - BORDER_ROWS) % SCALE != 0) {
        memcpy(strip[output_row], strip[output_row - 1], sizeof(strip[output_row]));
        return;
    }
    const uint16_t *source = frame + ((panel_y - BORDER_ROWS) / SCALE) * DISPLAY_WIDTH;
    for (unsigned x = 0; x < DISPLAY_WIDTH; ++x) {
        const uint16_t pixel = source[x];
        const unsigned red = pixel >> 11;
        const unsigned green = (pixel >> 5) & 63U;
        const unsigned blue = pixel & 31U;
        for (unsigned copy = 0; copy < SCALE; ++copy) {
            uint8_t *target = strip[output_row][x * SCALE + copy];
            target[0] = (uint8_t)((red << 3) | ((red >> 4) << 2));
            target[1] = (uint8_t)(green << 2);
            target[2] = (uint8_t)((blue << 3) | ((blue >> 4) << 2));
        }
    }
}

static bool present_frame(void)
{
    for (unsigned y = 0; y < ILI9488_HEIGHT; y += STRIP_ROWS) {
        const unsigned remaining = ILI9488_HEIGHT - y;
        const unsigned rows = remaining < STRIP_ROWS ? remaining : STRIP_ROWS;
        for (unsigned row = 0; row < rows; ++row) {
            scale_row(row, y + row);
        }
        if (!ili9488_write_rows(y, rows, strip)) {
            return false;
        }
        poll_button();
    }
    return true;
}

int main(void)
{
    board_init();
    animation_init();
    canvas_t canvas = {.pixels = frame};
    uint32_t previous_ms = board_millis();
    uint32_t fps_since_ms = previous_ms;
    uint64_t elapsed_ms = 0;
    unsigned fps = 0, frames = 0;
    bool ready = false;

    for (;;) {
        if (!ready && !ili9488_init()) {
            board_delay_ms(250);
            continue;
        }
        const uint32_t now = board_millis();
        elapsed_ms += (uint32_t)(now - previous_ms);
        previous_ms = now;
        poll_button();
        animation_render_us(&canvas, elapsed_ms * 1000U, scene, fps);
        if (!present_frame()) {
            ready = false;
            lcd_bus_backlight(false);
            board_delay_ms(250);
            continue;
        }
        if (!ready) {
            lcd_bus_backlight(true);
            ready = true;
        }
        ++frames;
        const uint32_t completed_ms = board_millis();
        const uint32_t interval = completed_ms - fps_since_ms;
        if (interval >= 1000U) {
            fps = (frames * 1000U + interval / 2U) / interval;
            fps_since_ms = completed_ms;
            frames = 0;
        }
    }
}
