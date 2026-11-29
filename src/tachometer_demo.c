#include "tachometer_demo.h"

#include <string.h>

enum {
    DEMO_SECONDS = 6,
#ifdef LCD_TACHOMETER_RGB666
    FRAME_BYTES = DISPLAY_PIXELS * sizeof(tachometer_pixel_t)
#else
    FRAME_BYTES = DISPLAY_PIXELS
#endif
};

/* Each second starts with changes relative to the shared base image.
 * The following frames contain changes relative to the preceding frame.
 */
extern const struct {
#ifndef LCD_TACHOMETER_RGB666
    uint16_t palette[256];
#endif
    uint32_t fps;
    uint32_t offsets[DEMO_SECONDS];
    uint8_t base[FRAME_BYTES];
    uint8_t frames[];
} tachometer_asset;

#ifdef LCD_TACHOMETER_RGB666
static uint8_t decoded[FRAME_BYTES]
    __attribute__((section(".sram2"), aligned(32)));
#else
static uint8_t decoded[FRAME_BYTES];
#endif
static const uint8_t *next_frame;
static unsigned cached_frame = UINT32_MAX;
static unsigned rpm;

static unsigned read_le16(void)
{
    const unsigned value = (unsigned)next_frame[0] | ((unsigned)next_frame[1] << 8U);
    next_frame += 2;
    return value;
}

static void decode_delta(void)
{
    rpm = read_le16();
    unsigned pos = 0;
    unsigned control;
    while ((control = *next_frame++) != 0U) {
        if (control == 255U) {
            pos += read_le16();
        } else if ((control & 128U) != 0U) {
            pos += (control & 127U) + 1U;
        } else {
            memcpy(decoded + pos, next_frame, control);
            next_frame += control;
            pos += control;
        }
    }
}

static void decode_frame(unsigned frame)
{
    const unsigned second = frame / tachometer_asset.fps;
    if (cached_frame > frame || cached_frame / tachometer_asset.fps != second) {
        next_frame = tachometer_asset.frames + tachometer_asset.offsets[second];
        memcpy(decoded, tachometer_asset.base, sizeof(decoded));
        decode_delta();
        cached_frame = second * tachometer_asset.fps;
    }
    while (cached_frame < frame) {
        decode_delta();
        ++cached_frame;
    }
}

static const char *format_counter(char *text, unsigned digits, unsigned value)
{
    for (unsigned i = digits; i > 0; --i) {
        text[i - 1] = (char)('0' + value % 10U);
        value /= 10U;
    }
    for (unsigned i = 0; i + 1 < digits && *text == '0'; ++i) { ++text; }
    return text;
}

void tachometer_demo_render(tachometer_pixel_t pixels[DISPLAY_PIXELS], uint64_t elapsed_us,
                            unsigned measured_fps)
{
    const unsigned phase_us = (unsigned)(elapsed_us % (DEMO_SECONDS * 1000000ULL));
    const unsigned sample = (phase_us * tachometer_asset.fps + 500000U) / 1000000U;
    const unsigned frame = sample % (DEMO_SECONDS * tachometer_asset.fps);
    decode_frame(frame);
    char fps_text[] = "000 FPS";
    char rpm_text[] = "0000 RPM";
    const char *fps_label = format_counter(fps_text, 3, measured_fps);
    const char *rpm_label = format_counter(rpm_text, 4, rpm);
    const int y = DISPLAY_HEIGHT - 10;
    const int rpm_width = (int)strlen(rpm_label) * 6 - 1;
    const int x = DISPLAY_WIDTH - 3 - rpm_width;
#ifdef LCD_TACHOMETER_RGB666
    memcpy(pixels, decoded, sizeof(decoded));
    const display_rgb666_t color = rpm >= 7000U
        ? (display_rgb666_t){252, 80, 72} : (display_rgb666_t){252, 192, 76};
    graphics_text_rgb666(pixels, 3, y, fps_label, (display_rgb666_t){236, 240, 248});
    graphics_text_rgb666(pixels, x, y, rpm_label, color);
#else
    for (unsigned i = 0; i < DISPLAY_PIXELS; ++i) {
        pixels[i] = tachometer_asset.palette[decoded[i]];
    }
    canvas_t canvas = {.pixels = pixels};
    const uint16_t color = rpm >= 7000U ? rgb565(255, 81, 72) : rgb565(255, 193, 77);
    graphics_text(&canvas, 3, y, fps_label, rgb565(237, 243, 250));
    graphics_text(&canvas, x, y, rpm_label, color);
#endif
}
