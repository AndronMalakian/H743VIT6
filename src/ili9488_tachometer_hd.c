#include "board.h"
#include "graphics.h"
#include "ili9488.h"
#include "lcd_bus.h"

#include <string.h>

enum {
    WIDTH = 400, HEIGHT = ILI9488_HEIGHT, MARGIN = (ILI9488_WIDTH - WIDTH) / 2,
    TILE_WIDTH = 20, TILE_ROWS = 8, TILES_PER_ROW = WIDTH / TILE_WIDTH,
    DEMO_SECONDS = 6, HUD_ROWS = 32, HUD_SCALE = 2, MIX_ONE = 256,
    MARGIN_STRIP_ROWS = WIDTH * TILE_ROWS / MARGIN
};

extern const struct {
    display_rgb666_t palette[256];
    uint32_t fps;
    uint32_t offsets[DEMO_SECONDS];
    uint8_t base[WIDTH * HEIGHT];
    uint8_t frames[];
} tachometer_asset;

static uint8_t decoded[HEIGHT][WIDTH] __attribute__((section(".axi_buffers")));
static uint8_t left_frame[HEIGHT][WIDTH] __attribute__((section(".axi_buffers")));
static uint8_t shown[HEIGHT][WIDTH] __attribute__((section(".axi_buffers")));
static uint32_t moving_tiles[HEIGHT / TILE_ROWS];
static uint32_t pair_dirty[HEIGHT / TILE_ROWS];
static display_rgb666_t buffers[2][WIDTH * TILE_ROWS]
    __attribute__((section(".framebuffers"), aligned(32)));
static display_rgb666_t hud[HUD_ROWS / HUD_SCALE][DISPLAY_WIDTH];

_Static_assert(sizeof(display_rgb666_t) == ILI9488_PIXEL_BYTES, "Expected packed RGB666");
_Static_assert(TILES_PER_ROW < 32 && WIDTH % TILE_WIDTH == 0 && HEIGHT % TILE_ROWS == 0,
               "Dirty tiles must fit the screen and bit mask");
_Static_assert(MARGIN * HUD_ROWS <= WIDTH * TILE_ROWS && HEIGHT % MARGIN_STRIP_ROWS == 0,
               "Side bars and HUD must fit the transfer buffer");
_Static_assert(sizeof(buffers[0]) % 8U == 0U, "Both transfer buffers must be aligned for DMA");

/* Inspect the displayed-frame cadence and transfer size through ST-LINK. */
volatile uint32_t ili9488_hd_frames;
volatile uint32_t ili9488_hd_fps;
volatile uint32_t ili9488_hd_pixels;

static void decode_frame(unsigned frame)
{
    static unsigned cached_frame = UINT32_MAX;
    static const uint8_t *next_frame;
    const unsigned second = frame / tachometer_asset.fps;
    if (cached_frame == UINT32_MAX || cached_frame > frame ||
        cached_frame / tachometer_asset.fps != second) {
        memcpy(decoded, tachometer_asset.base, sizeof(decoded));
        next_frame = tachometer_asset.frames + tachometer_asset.offsets[second];
        cached_frame = second * tachometer_asset.fps;
    } else {
        ++cached_frame;
    }

    uint8_t *image = (uint8_t *)decoded;
    for (; cached_frame <= frame; ++cached_frame) {
        unsigned position = 0;
        unsigned control;
        while ((control = *next_frame++) != 0) {
            if (control == 255U) {
                position += (unsigned)next_frame[0] | ((unsigned)next_frame[1] << 8);
                next_frame += 2;
            } else if ((control & 128U) != 0) {
                position += (control & 127U) + 1U;
            } else {
                memcpy(image + position, next_frame, control);
                next_frame += control;
                position += control;
            }
        }
    }
    cached_frame = frame;
}

static uint32_t dirty_tiles(const uint8_t a[HEIGHT][WIDTH],
                            const uint8_t b[HEIGHT][WIDTH], unsigned y)
{
    uint32_t mask = 0;
    for (unsigned tile = 0; tile < TILES_PER_ROW; ++tile) {
        const unsigned x = tile * TILE_WIDTH;
        for (unsigned row = 0; row < TILE_ROWS; ++row) {
            if (memcmp(&a[y + row][x], &b[y + row][x], TILE_WIDTH) != 0) {
                mask |= 1U << tile;
                break;
            }
        }
    }
    return mask;
}

static void prepare_pair(unsigned frame, bool full)
{
    const unsigned frame_count = DEMO_SECONDS * tachometer_asset.fps;
    decode_frame(frame);
    memcpy(left_frame, decoded, sizeof(left_frame));
    decode_frame((frame + 1U) % frame_count);
    for (unsigned y = 0; y < HEIGHT; y += TILE_ROWS) {
        const unsigned band = y / TILE_ROWS;
        const uint32_t moving = dirty_tiles(left_frame, decoded, y);
        /* Restore every area interpolated during the previous pair, even
         * when the current endpoints agree there.
         */
        pair_dirty[band] = full ? (1U << TILES_PER_ROW) - 1U
                                : dirty_tiles(shown, left_frame, y) | moving_tiles[band] | moving;
        moving_tiles[band] = moving;
    }
}

static uint8_t blend_channel(uint8_t a, uint8_t b, unsigned mix)
{
    /* Palette channels are RGB666, stored in the upper six bits. */
    return (uint8_t)((((MIX_ONE - mix) * a + mix * b + 2U * MIX_ONE) >> 8) & 0xfcU);
}

static display_rgb666_t blend_pixel(unsigned y, unsigned x, unsigned mix)
{
    const unsigned first = left_frame[y][x], second = decoded[y][x];
    const display_rgb666_t a = tachometer_asset.palette[first];
    if (first == second || mix == 0U) {
        return a;
    }
    const display_rgb666_t b = tachometer_asset.palette[second];
    /* Keep the baked RPM text sharp instead of blending two sets of digits. */
    if (y >= HEIGHT - 25U) {
        return mix < MIX_ONE / 2U ? a : b;
    }
    return (display_rgb666_t){blend_channel(a.red, b.red, mix),
                              blend_channel(a.green, b.green, mix),
                              blend_channel(a.blue, b.blue, mix)};
}

static bool present_frame(bool new_pair, unsigned mix)
{
    unsigned transferred = 0;
    unsigned buffer = 0;
    for (unsigned y = 0; y < HEIGHT; y += TILE_ROWS) {
        const unsigned band = y / TILE_ROWS;
        const uint32_t dirty = new_pair ? pair_dirty[band] : moving_tiles[band];
        for (unsigned tile = 0; tile < TILES_PER_ROW;) {
            if ((dirty & (1U << tile)) == 0U) {
                ++tile;
                continue;
            }
            const unsigned first = tile++;
            while (tile < TILES_PER_ROW && (dirty & (1U << tile)) != 0U) {
                ++tile;
            }
            const unsigned x = first * TILE_WIDTH, width = (tile - first) * TILE_WIDTH;
            display_rgb666_t *pixels = buffers[buffer];
            for (unsigned row = 0; row < TILE_ROWS; ++row) {
                for (unsigned column = 0; column < width; ++column) {
                    pixels[row * width + column] = blend_pixel(y + row, x + column, mix);
                }
            }
            if (!ili9488_write_region_async(MARGIN + x, y, width, TILE_ROWS, pixels)) {
                return false;
            }
            buffer ^= 1U;
            transferred += width * TILE_ROWS;
        }
    }
    if (!lcd_bus_wait()) {
        return false;
    }
    if (new_pair) {
        memcpy(shown, left_frame, sizeof(shown));
    }
    ili9488_hd_pixels = transferred;
    return true;
}

static bool clear_margins(void)
{
    display_rgb666_t *pixels = buffers[0];
    memset(pixels, 0, sizeof(buffers[0]));
    for (unsigned y = 0; y < HEIGHT; y += MARGIN_STRIP_ROWS) {
        if (!ili9488_write_region(0, y, MARGIN, MARGIN_STRIP_ROWS, pixels) ||
            !ili9488_write_region(ILI9488_WIDTH - MARGIN, y, MARGIN, MARGIN_STRIP_ROWS, pixels)) {
            return false;
        }
    }
    return true;
}

static bool show_fps(unsigned fps)
{
    const display_rgb666_t color = {236, 240, 248};
    char text[] = "000";
    for (unsigned digit = 3; digit != 0; --digit) {
        text[digit - 1] = (char)('0' + fps % 10U);
        fps /= 10U;
    }
    unsigned leading = 0;
    while (leading < 2 && text[leading] == '0') {
        ++leading;
    }
    memset(hud, 0, sizeof(hud));
    graphics_text_rgb666(&hud[0][0], 1, 0, text + leading, color);
    graphics_text_rgb666(&hud[0][0], 1, 8, "FPS", color);
    display_rgb666_t *pixels = buffers[0];
    for (unsigned y = 0; y < HUD_ROWS; ++y) {
        for (unsigned x = 0; x < MARGIN; ++x) {
            pixels[y * MARGIN + x] = hud[y / HUD_SCALE][x / HUD_SCALE];
        }
    }
    return ili9488_write_region(0, HEIGHT - HUD_ROWS, MARGIN, HUD_ROWS, pixels);
}

int main(void)
{
    board_init();
    for (;;) {
        if (ili9488_init() && clear_margins() && show_fps(0)) {
            uint32_t previous_ms = board_millis(), fps_since_ms = previous_ms;
            uint32_t previous_count = ili9488_hd_frames;
            uint64_t elapsed_ms = 0;
            unsigned shown_frame = UINT32_MAX;
            unsigned shown_mix = UINT32_MAX;
            for (;;) {
                const uint32_t now = board_millis();
                elapsed_ms += (uint32_t)(now - previous_ms);
                previous_ms = now;
                const unsigned phase = (elapsed_ms % (DEMO_SECONDS * 1000U)) *
                                       tachometer_asset.fps * MIX_ONE / 1000U;
                const unsigned frame = phase / MIX_ONE, mix = phase % MIX_ONE;
                const bool new_pair = frame != shown_frame;
                if (!new_pair && mix == shown_mix) {
                    board_delay_ms(1);
                    continue;
                }
                if (new_pair) {
                    prepare_pair(frame, shown_frame == UINT32_MAX);
                }
                if (!present_frame(new_pair, mix)) {
                    break;
                }
                shown_frame = frame;
                shown_mix = mix;
                lcd_bus_backlight(true);
                if (ili9488_hd_pixels != 0U) {
                    ++ili9488_hd_frames;
                }
                const uint32_t completed_ms = board_millis();
                const uint32_t interval = completed_ms - fps_since_ms;
                if (interval >= 1000U) {
                    const unsigned count = ili9488_hd_frames - previous_count;
                    ili9488_hd_fps = (count * 1000U + interval / 2U) / interval;
                    if (!show_fps(ili9488_hd_fps)) {
                        break;
                    }
                    previous_count = ili9488_hd_frames;
                    fps_since_ms = completed_ms;
                }
            }
        }
        lcd_bus_backlight(false);
        board_delay_ms(250);
    }
}
