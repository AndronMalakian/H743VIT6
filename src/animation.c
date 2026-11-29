#include "animation.h"

#include <math.h>

static int16_t wave[256];
static uint16_t palette[256];

static uint32_t hash(uint32_t value)
{
    value ^= value >> 16;
    value *= 0x7feb352dU;
    value ^= value >> 15;
    value *= 0x846ca68bU;
    return value ^ (value >> 16);
}

void animation_init(void)
{
    for (unsigned i = 0; i < 256; ++i) {
        wave[i] = (int16_t)(sinf((float)i * 6.2831853f / 256.0f) * 127.0f);
    }
    for (unsigned i = 0; i < 256; ++i) {
        const uint8_t r = (uint8_t)(128 + wave[i]);
        const uint8_t g = (uint8_t)(128 + wave[(i + 85U) & 255U]);
        const uint8_t b = (uint8_t)(128 + wave[(i + 170U) & 255U]);
        palette[i] = rgb565(r, g, b);
    }
}

/* Interpolated lookup, input/output in Q8: fractional phases survive all the
 * way to the pixel color, instead of freezing effects on integer time steps.
 */
static int32_t sample_wave(uint32_t phase)
{
    const unsigned index = (phase >> 8) & 255U;
    const int32_t fraction = (int32_t)(phase & 255U);
    return wave[index] * (256 - fraction) + wave[(index + 1U) & 255U] * fraction;
}

static uint16_t sample_palette(uint32_t phase)
{
    const unsigned index = (phase >> 8) & 255U;
    const unsigned fraction = phase & 255U;
    const uint16_t a = palette[index], b = palette[(index + 1U) & 255U];
    const unsigned red = ((a >> 11) * (256U - fraction) + (b >> 11) * fraction + 128U) >> 8;
    const unsigned green = (((a >> 5) & 63U) * (256U - fraction) +
                            ((b >> 5) & 63U) * fraction + 128U) >> 8;
    const unsigned blue = ((a & 31U) * (256U - fraction) + (b & 31U) * fraction + 128U) >> 8;
    return (uint16_t)((red << 11) | (green << 5) | blue);
}

static void draw_cube(canvas_t *canvas, uint64_t time_us)
{
    /* Bound the angle so floating-point precision stays stable over long runs. */
    const float angle = (float)(time_us % 128000000ULL) * (6.2831853f / 8000000.0f);
    const float sa = sinf(angle), ca = cosf(angle);
    const float sb = sinf(angle * 0.75f), cb = cosf(angle * 0.75f);
    float px[8], py[8];
    float depth[8];
    for (unsigned i = 0; i < 8; ++i) {
        const float x = (i & 1U) != 0U ? 1.0f : -1.0f;
        const float y = (i & 2U) != 0U ? 1.0f : -1.0f;
        const float z = (i & 4U) != 0U ? 1.0f : -1.0f;
        const float rx = x * ca + z * sa;
        const float rz = z * ca - x * sa;
        const float ry = y * cb - rz * sb;
        depth[i] = rz * cb + y * sb + 4.0f;
        px[i] = 80.0f + rx * 65.0f / depth[i];
        py[i] = DISPLAY_HEIGHT / 2.0f + ry * 65.0f / depth[i];
    }
    struct edge { unsigned a, b; float z; } edges[12];
    unsigned edge_count = 0;
    for (unsigned i = 0; i < 8; ++i) {
        for (unsigned axis = 1; axis <= 4; axis <<= 1) {
            const unsigned j = i ^ axis;
            if (j < i) { continue; }
            struct edge edge = {.a = i, .b = j, .z = depth[i] + depth[j]};
            unsigned pos = edge_count++;
            while (pos > 0 && edges[pos - 1].z < edge.z) {
                edges[pos] = edges[pos - 1];
                --pos;
            }
            edges[pos] = edge;
        }
    }
    for (unsigned k = 0; k < edge_count; ++k) {
        const unsigned i = edges[k].a, j = edges[k].b;
        /* Continuous shading avoids a cyan/magenta pop when an edge crosses Z=4. */
        const float near = fminf(1.0f, fmaxf(0.0f, (10.0f - edges[k].z) * 0.25f));
        const uint16_t glow = rgb565((uint8_t)(40.0f * (1.0f - near)),
                                     (uint8_t)(50.0f * near), (uint8_t)(48.0f + 17.0f * near));
        const uint16_t edge = rgb565((uint8_t)(238.0f - 143.0f * near),
                                     (uint8_t)(80.0f + 175.0f * near), 255);
        graphics_line_aa(canvas, px[i] - 1.0f, py[i], px[j] - 1.0f, py[j], glow);
        graphics_line_aa(canvas, px[i] + 1.0f, py[i], px[j] + 1.0f, py[j], glow);
        graphics_line_aa(canvas, px[i], py[i], px[j], py[j], edge);
    }
    for (unsigned i = 0; i < 8; ++i) {
        graphics_point_aa(canvas, px[i], py[i], rgb565(235, 255, 255));
    }
}

static void warp(canvas_t *canvas, uint64_t time_us)
{
    for (int y = 0; y < DISPLAY_HEIGHT; ++y) {
        const uint16_t color = rgb565((uint8_t)(3 + y / 14), 2, (uint8_t)(13 + y / 4));
        graphics_rect(canvas, 0, y, DISPLAY_WIDTH, 1, color);
    }
    /* Perspective grid with rows accelerating toward the viewer. */
    const int horizon = DISPLAY_HEIGHT / 2 + 8;
    const uint16_t grid = rgb565(45, 12, 73);
    for (int x = -240; x <= 400; x += 40) {
        graphics_line(canvas, 80, horizon - 1, x, DISPLAY_HEIGHT - 1, grid);
    }
    for (unsigned i = 0; i < 8; ++i) {
        const uint32_t t = (uint32_t)((time_us % 6144000ULL) * 256U / 24000U);
        const float phase = (float)((i * 32U * 256U + t) & 65535U) / 256.0f;
        const float y = horizon + phase * phase * ((DISPLAY_HEIGHT - horizon) / 65536.0f);
        graphics_line_aa(canvas, 0.0f, y, DISPLAY_WIDTH - 1.0f, y, grid);
    }
    for (unsigned i = 0; i < 90; ++i) {
        const uint32_t seed = hash(i + 17U);
        const int sx = (int)(seed & 1023U) - 512;
        const int sy = (int)((seed >> 10) & 511U) - 256;
        const uint32_t travel = (uint32_t)((time_us % 3072000ULL) * 256U / 3000U);
        const float z = 64.0f + (float)(((seed & 1023U) * 256U - travel) & 262143U) / 256.0f;
        const float x = 80.0f + (float)(sx * 100) / z;
        const float y = DISPLAY_HEIGHT / 2.0f + (float)(sy * 100) / z;
        const float tail_x = 80.0f + (float)(sx * 100) / (z + 55.0f);
        const float tail_y = DISPLAY_HEIGHT / 2.0f + (float)(sy * 100) / (z + 55.0f);
        const uint8_t light = (uint8_t)(255.0f - z * 180.0f / 1088.0f);
        const uint16_t star = rgb565(light / 2, light, light);
        graphics_line_aa(canvas, tail_x, tail_y, x, y, star);
        graphics_point_aa(canvas, x, y, star);
    }
    draw_cube(canvas, time_us);
}

static void plasma(canvas_t *canvas, uint64_t time_us)
{
    const uint32_t t = (uint32_t)((time_us % 5632000ULL) * 256U / 22000U);
    const int center_x = 80 * 256 + sample_wave(t * 2U) / 3;
    const int center_y = DISPLAY_HEIGHT / 2 * 256 + sample_wave(t + 64U * 256U) / 6;
    for (int y = 0; y < DISPLAY_HEIGHT; ++y) {
        for (int x = 0; x < DISPLAY_WIDTH; ++x) {
            const int dx = x * 256 - center_x, dy = y * 256 - center_y;
            const uint32_t radial = (uint32_t)(dx * dx + dy * dy) / (40U * 256U);
            const int32_t value = sample_wave((unsigned)x * 3U * 256U + t * 2U) +
                sample_wave((unsigned)y * 5U * 256U - t) +
                sample_wave((unsigned)(x + y) * 2U * 256U + t) +
                sample_wave(radial - t * 3U);
            canvas->pixels[y * DISPLAY_WIDTH + x] = sample_palette((uint32_t)(128 * 256 + value / 4));
        }
    }
    draw_cube(canvas, time_us);
}

void animation_render(canvas_t *canvas, uint32_t time_ms, unsigned scene, unsigned fps)
{
    animation_render_us(canvas, (uint64_t)time_ms * 1000U, scene, fps);
}

void animation_render_us(canvas_t *canvas, uint64_t time_us, unsigned scene, unsigned fps)
{
    if ((scene & 1U) == 0U) { warp(canvas, time_us); }
    else { plasma(canvas, time_us); }

    graphics_rect(canvas, 0, 0, DISPLAY_WIDTH, 11, rgb565(4, 7, 17));
    const int footer = DISPLAY_HEIGHT - 11;
    graphics_rect(canvas, 0, footer, DISPLAY_WIDTH, 11, rgb565(4, 7, 17));
    const uint16_t cyan = rgb565(60, 230, 225);
    graphics_text(canvas, 3, 2, "H743 / NEON", cyan);
    char counter[] = "000 FPS";
    if (fps > 999U) { fps = 999U; }
    counter[0] = (char)('0' + fps / 100U);
    counter[1] = (char)('0' + fps / 10U % 10U);
    counter[2] = (char)('0' + fps % 10U);
    graphics_text(canvas, 116, 2, counter, rgb565(210, 230, 245));
    graphics_text(canvas, 3, footer + 3, (scene & 1U) == 0U ? "HYPERSPACE" : "PLASMA FIELD", cyan);
    graphics_text(canvas, 110, footer + 3, "K1 NEXT", rgb565(255, 100, 195));
    graphics_line(canvas, 0, 10, 159, 10, rgb565(12, 65, 78));
    graphics_line(canvas, 0, footer, 159, footer, rgb565(12, 65, 78));
}
