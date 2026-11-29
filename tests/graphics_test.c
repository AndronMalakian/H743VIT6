#include "animation.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

static struct {
    uint16_t before[16];
    uint16_t pixels[DISPLAY_PIXELS];
    uint16_t after[16];
} guarded;

static void check_guards(void)
{
    for (unsigned i = 0; i < 16; ++i) {
        assert(guarded.before[i] == 0xa55aU);
        assert(guarded.after[i] == 0xa55aU);
    }
}

int main(void)
{
    for (unsigned i = 0; i < 16; ++i) {
        guarded.before[i] = guarded.after[i] = 0xa55aU;
    }
    canvas_t canvas = {.pixels = guarded.pixels};
    assert(rgb565(255, 0, 0) == 0xf800U);
    assert(rgb565(0, 255, 0) == 0x07e0U);
    assert(rgb565(0, 0, 255) == 0x001fU);

    /* A partly offscreen rectangle must touch exactly the visible 3x4 area. */
    graphics_clear(&canvas, 0);
    graphics_rect(&canvas, -2, -3, 5, 7, 0xffff);
    unsigned count = 0;
    for (unsigned i = 0; i < DISPLAY_PIXELS; ++i) { count += guarded.pixels[i] != 0; }
    assert(count == 12);
    check_guards();

    /* Verify all edges, trivial rejection and line clipping through the screen. */
    graphics_clear(&canvas, 0);
    graphics_line(&canvas, -2000, 20, 2000, 20, 0xffff);
    graphics_line(&canvas, 30, -2000, 30, 2000, 0xffff);
    graphics_line(&canvas, -20, -30, -4, -2, 0xffff);
    assert(guarded.pixels[20 * DISPLAY_WIDTH] == 0xffff);
    assert(guarded.pixels[20 * DISPLAY_WIDTH + 159] == 0xffff);
    assert(guarded.pixels[30] == 0xffff);
    assert(guarded.pixels[79 * DISPLAY_WIDTH + 30] == 0xffff);
    graphics_text(&canvas, -10, -4, "LEFT", 0xffff);
    graphics_text(&canvas, 156, 76, "RIGHT", 0xffff);
    check_guards();

    graphics_clear(&canvas, 0);
    graphics_point_aa(&canvas, 10.5f, 10.5f, 0xffff);
    const uint16_t quarter = guarded.pixels[10 * DISPLAY_WIDTH + 10];
    assert(quarter != 0 && quarter != 0xffff);
    assert(quarter == guarded.pixels[10 * DISPLAY_WIDTH + 11]);
    assert(quarter == guarded.pixels[11 * DISPLAY_WIDTH + 10]);
    assert(quarter == guarded.pixels[11 * DISPLAY_WIDTH + 11]);
    graphics_line_aa(&canvas, -2000.0f, 20.25f, 2000.0f, 20.25f, 0xffff);
    assert(guarded.pixels[20 * DISPLAY_WIDTH + 30] >
           guarded.pixels[21 * DISPLAY_WIDTH + 30]);
    assert(guarded.pixels[21 * DISPLAY_WIDTH + 30] != 0);
    graphics_line_aa(&canvas, 30.25f, -2000, 30.25f, 2000, 0xffff);
    graphics_line_aa(&canvas, -2000, -3000, -10, -20, 0xffff);
    graphics_point_aa(&canvas, NAN, INFINITY, 0xffff);
    graphics_line_aa(&canvas, NAN, 10, 20, 30, 0xffff);
    check_guards();

    animation_init();
    /* Exercise both scenes, projected coordinates, long uptimes and tick wrap. */
    static const uint32_t times[] = {0, 1, 999, 7999, 127999, 128000,
                                     0x7fffffffU, 0xfffffff0U, 0xffffffffU};
    for (unsigned scene = 0; scene < 2; ++scene) {
        for (unsigned frame = 0; frame < 300; ++frame) {
            animation_render(&canvas, frame * 137U, scene, 30);
            check_guards();
        }
        for (unsigned i = 0; i < sizeof(times) / sizeof(times[0]); ++i) {
            animation_render(&canvas, times[i], scene, 999);
            check_guards();
        }
    }
    static uint16_t first[DISPLAY_PIXELS];
    animation_render(&canvas, 1234, 0, 30);
    memcpy(first, guarded.pixels, sizeof(first));
    animation_render(&canvas, 1234, 1, 30);
    assert(memcmp(first, guarded.pixels, sizeof(first)) != 0);
    animation_render(&canvas, 1234, 0, 30);
    assert(memcmp(first, guarded.pixels, sizeof(first)) == 0);

    /* The plasma used to freeze for 22 ms. Outside the cube, two poses only
     * 4 ms apart must now change too, including fractional center/radial motion.
     */
    animation_render_us(&canvas, 1000, 1, 120);
    memcpy(first, guarded.pixels, sizeof(first));
    animation_render_us(&canvas, 5000, 1, 120);
    unsigned changed = 0;
    for (int y = 16; y < 64; ++y) {
        for (int x = 0; x < 40; ++x) {
            const unsigned index = (unsigned)(y * DISPLAY_WIDTH + x);
            changed += first[index] != guarded.pixels[index];
        }
    }
    assert(changed > 50);
    check_guards();
    puts("Renderer: clipping, guards, 600 frames, tick wrap and deterministic output OK");
    return 0;
}
