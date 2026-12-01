#ifndef DISPLAY_H
#define DISPLAY_H

#include <stdbool.h>
#include <stdint.h>

#define DISPLAY_WIDTH 160
#ifdef LCD_ILI9488_ANIMATION
/* Logical canvas for 3x scaling to the ILI9488 with one border row per edge. */
#define DISPLAY_HEIGHT 106
#elif defined(LCD_EXTERNAL)
#define DISPLAY_HEIGHT 128
#else
#define DISPLAY_HEIGHT 80
#endif
#define DISPLAY_PIXELS (DISPLAY_WIDTH * DISPLAY_HEIGHT)

/* Three wire bytes per RGB666 pixel, with each channel in bits 7:2. */
typedef struct {
    uint8_t red, green, blue;
} display_rgb666_t;

typedef enum {
    DISPLAY_ORIENTATION_0,   /* Landscape. */
    DISPLAY_ORIENTATION_90,  /* Portrait, clockwise. */
    DISPLAY_ORIENTATION_180, /* Landscape, upside down. */
    DISPLAY_ORIENTATION_270  /* Portrait, counterclockwise. */
} display_orientation_t;

/* Call after board_init(). Commands and transfers have a finite timeout.
 * RGB565 pixels are native uint16_t values, row-major, top left first,
 * using display_width() and display_height() for the current orientation.
 * The synchronous API returns only after the last bit is transmitted.
 */
bool display_init(void);
/* Defaults to 180 degrees on the board and 0 on the external panel. A successful
 * selection persists through display_init() / error recovery. After changing
 * orientation, redraw the complete frame using its new dimensions.
 */
bool display_set_orientation(display_orientation_t orientation);
display_orientation_t display_get_orientation(void);
unsigned display_width(void);
unsigned display_height(void);
bool display_present(const uint16_t pixels[DISPLAY_PIXELS]);
/* DMA path: pixels must be 8-byte aligned in D2 SRAM1 (0x30000000..0x3001ffff).
 * Keep the buffer unchanged until display_wait() completes. Data cache is
 * disabled by this board setup. Starting another frame waits for the previous
 * one; drawing into a second buffer can overlap the active transfer.
 */
bool display_present_async(const uint16_t pixels[DISPLAY_PIXELS]);
#ifdef LCD_EXTERNAL
/* The same DMA buffer contract, using the ST7735S 18-bit pixel format. */
bool display_present_rgb666_async(const display_rgb666_t pixels[DISPLAY_PIXELS]);
#endif
/* Same DMA contract. Supply width * height tightly packed pixels. */
bool display_present_region_async(unsigned x, unsigned y, unsigned width,
                                  unsigned height, const uint16_t *pixels);
bool display_wait(void);
void display_backlight(bool enabled);

#endif
