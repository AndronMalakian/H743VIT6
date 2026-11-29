#include "animation.h"

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "Usage: %s time_ms scene > frame.ppm\n", argv[0]);
        return 1;
    }
    static uint16_t pixels[DISPLAY_PIXELS];
    canvas_t canvas = {.pixels = pixels};
    animation_init();
    animation_render(&canvas, (uint32_t)strtoul(argv[1], NULL, 10),
                     (unsigned)strtoul(argv[2], NULL, 10), 120);
    printf("P6\n%d %d\n255\n", DISPLAY_WIDTH, DISPLAY_HEIGHT);
    for (unsigned i = 0; i < DISPLAY_PIXELS; ++i) {
        const uint16_t pixel = pixels[i];
        const unsigned r = (pixel >> 11) & 31U;
        const unsigned g = (pixel >> 5) & 63U;
        const unsigned b = pixel & 31U;
        const unsigned char rgb[] = {
            (unsigned char)(r * 255U / 31U),
            (unsigned char)(g * 255U / 63U),
            (unsigned char)(b * 255U / 31U)
        };
        if (fwrite(rgb, 1, sizeof(rgb), stdout) != sizeof(rgb)) { return 1; }
    }
    return 0;
}
