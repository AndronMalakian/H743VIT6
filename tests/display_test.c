#include "display.h"
#include "lcd_bus.h"
#include "board.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static struct {
    uint8_t command;
    uint16_t length;
    uint8_t data[16];
} commands[64];
static unsigned command_count;
static unsigned delay_ms;
static bool fail_next_command;
static bool fail_pixels;
static bool fail_wait;
static bool transfer_pending;
static bool backlight;
static const uint16_t *sent_pixels;
static unsigned sent_count;
#ifdef LCD_EXTERNAL
static const void *sent_bytes;
#endif

void lcd_bus_init(void) {}
void lcd_bus_backlight(bool enabled) { backlight = enabled; }
void board_delay_ms(uint32_t ms) { delay_ms += ms; }

bool lcd_bus_command(uint8_t command, const uint8_t *parameters, uint16_t count)
{
    /* Hardware bus must serialize commands after an active frame transfer. */
    if (!lcd_bus_wait()) { return false; }
    if (fail_next_command) {
        fail_next_command = false;
        return false;
    }
    assert(command_count < 64);
    assert(count <= 16);
    commands[command_count].command = command;
    commands[command_count].length = count;
    if (count != 0) {
        assert(parameters != NULL);
        memcpy(commands[command_count].data, parameters, count);
    }
    ++command_count;
    return true;
}

bool lcd_bus_pixels(const uint16_t *pixels, uint16_t count)
{
    sent_pixels = pixels;
    sent_count = count;
    return !fail_pixels;
}

bool lcd_bus_pixels_async(const uint16_t *pixels, uint16_t count)
{
    if (!lcd_bus_pixels(pixels, count)) { return false; }
    transfer_pending = true;
    return true;
}

#ifdef LCD_EXTERNAL
bool lcd_bus_pixel_bytes_async(const void *pixels, uint16_t count)
{
    if (fail_pixels) { return false; }
    sent_bytes = pixels;
    sent_count = count;
    transfer_pending = true;
    return true;
}
#endif

bool lcd_bus_wait(void)
{
    transfer_pending = false;
    return !fail_wait;
}

int main(void)
{
#ifdef LCD_EXTERNAL
    const display_orientation_t default_orientation = DISPLAY_ORIENTATION_0;
    const uint8_t madctl[] = {0x60, 0xc0, 0xa0, 0x00};
    const uint8_t inversion_command = 0x20;
    const uint8_t landscape_y_offset = 2;
#else
    const display_orientation_t default_orientation = DISPLAY_ORIENTATION_180;
    const uint8_t madctl[] = {0x78, 0xd8, 0xb8, 0x18};
    const uint8_t inversion_command = 0x21;
    const uint8_t landscape_y_offset = 26;
#endif
    const uint8_t landscape_x_offset = 1;
    static uint16_t pixels[DISPLAY_PIXELS];
    assert(display_init());
    assert(display_get_orientation() == default_orientation);
    assert(!backlight);
    assert(delay_ms >= 270);
    assert(commands[0].command == 0x01);
    assert(commands[1].command == 0x11);
    bool inversion_configured = false;
    for (unsigned i = 0; i < command_count; ++i) {
        if (commands[i].command == inversion_command) {
            assert(commands[i].length == 0);
            inversion_configured = true;
        }
    }
    assert(inversion_configured);

    for (unsigned rotation = 0; rotation < 4; ++rotation) {
        command_count = 0;
        assert(display_set_orientation((display_orientation_t)rotation));
        assert(display_get_orientation() == (display_orientation_t)rotation);
        const bool portrait = (rotation & 1U) != 0;
        assert(display_width() == (portrait ? DISPLAY_HEIGHT : DISPLAY_WIDTH));
        assert(display_height() == (portrait ? DISPLAY_WIDTH : DISPLAY_HEIGHT));
        assert(commands[0].command == 0x36 && commands[0].length == 1);
        assert(commands[0].data[0] == madctl[rotation]);
        assert(display_present(pixels));
        assert(command_count == 4);
        assert(commands[1].command == 0x2a && commands[1].length == 4);
        assert(commands[2].command == 0x2b && commands[2].length == 4);
        assert(commands[3].command == 0x2c && commands[3].length == 0);
        const uint8_t landscape_x[] = {
            0, landscape_x_offset, 0, landscape_x_offset + DISPLAY_WIDTH - 1
        };
        const uint8_t landscape_y[] = {
            0, landscape_y_offset, 0, landscape_y_offset + DISPLAY_HEIGHT - 1
        };
        assert(memcmp(commands[1].data, portrait ? landscape_y : landscape_x, 4) == 0);
        assert(memcmp(commands[2].data, portrait ? landscape_x : landscape_y, 4) == 0);
        assert(sent_pixels == pixels && sent_count == DISPLAY_PIXELS);
    }
    const unsigned before = command_count;
    assert(!display_set_orientation((display_orientation_t)99));
    assert(!display_set_orientation((display_orientation_t)-1));
    assert(!display_present(NULL));
    assert(!display_present_async(NULL));
    assert(command_count == before);

    assert(display_set_orientation(default_orientation));
    command_count = 0;
    const unsigned video_y = (DISPLAY_HEIGHT - 80U) / 2;
    assert(!display_present_region_async(0, 0, 0, 80, pixels));
    assert(!display_present_region_async(0, 0, 160, 0, pixels));
    assert(!display_present_region_async(0, 0, 160, 80, NULL));
    assert(!display_present_region_async(1, video_y, 160, 80, pixels));
    assert(!display_present_region_async(0, UINT32_MAX, 160, 80, pixels));
    assert(!display_present_region_async(0, 0, UINT32_MAX, 80, pixels));
    assert(command_count == 0);
    assert(display_present_region_async(0, video_y, 160, 80, pixels));
    assert(commands[0].command == 0x2a && commands[0].data[1] == landscape_x_offset &&
           commands[0].data[3] == landscape_x_offset + 159);
    assert(commands[1].command == 0x2b && commands[1].data[1] == landscape_y_offset + video_y &&
           commands[1].data[3] == landscape_y_offset + video_y + 79);
    assert(command_count == 3 && transfer_pending && sent_count == 160 * 80);
    assert(display_wait());

#ifdef LCD_EXTERNAL
    static display_rgb666_t rgb666[DISPLAY_PIXELS];
    command_count = 0;
    assert(display_present_rgb666_async(rgb666));
    assert(command_count == 4 && commands[0].command == 0x3a && commands[0].data[0] == 0x06);
    assert(transfer_pending && sent_bytes == rgb666 && sent_count == 3 * DISPLAY_PIXELS);

    command_count = 0;
    assert(display_present_rgb666_async(rgb666));
    assert(command_count == 3 && commands[0].command == 0x2a);

    command_count = 0;
    fail_next_command = true;
    assert(!display_present_async(pixels));
    assert(command_count == 0);
    assert(display_present_async(pixels));
    assert(command_count == 4 && commands[0].command == 0x3a && commands[0].data[0] == 0x05);
    assert(transfer_pending && sent_pixels == pixels && sent_count == DISPLAY_PIXELS);
    assert(display_wait());
#endif

    assert(display_set_orientation(DISPLAY_ORIENTATION_90));
    fail_next_command = true;
    assert(!display_set_orientation(DISPLAY_ORIENTATION_0));
    assert(display_get_orientation() == DISPLAY_ORIENTATION_90);
    command_count = 0;
    assert(display_init());
    assert(display_get_orientation() == DISPLAY_ORIENTATION_90);
    assert(display_width() == DISPLAY_HEIGHT);
    fail_next_command = true;
    assert(!display_present(pixels));
    fail_pixels = false;
    command_count = 0;
    assert(display_present_async(pixels));
    assert(transfer_pending);
    assert(display_wait());
    assert(!transfer_pending);
    command_count = 0;
    assert(display_present_async(pixels));
    assert(display_set_orientation(DISPLAY_ORIENTATION_180));
    assert(!transfer_pending);
    fail_wait = true;
    assert(!display_wait());
    assert(!display_present_async(pixels));
    fail_wait = false;
    fail_pixels = true;
    command_count = 0;
    assert(!display_present(pixels));
    display_backlight(true);
    assert(backlight);
    display_backlight(false);
    assert(!backlight);
    puts("Display: four orientations, GRAM windows, failure propagation and recovery OK");
    return 0;
}
