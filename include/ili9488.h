#ifndef ILI9488_H
#define ILI9488_H

#include <stdbool.h>
#include <stdint.h>

enum { ILI9488_WIDTH = 480, ILI9488_HEIGHT = 320, ILI9488_PIXEL_BYTES = 3 };

bool ili9488_init(void);

/* Full-width RGB666 rows in DMA-accessible, 8-byte aligned SRAM1.
 * Returns after the last bit has been sent.
 */
bool ili9488_write_rows(unsigned y, unsigned rows, const void *pixels);
bool ili9488_write_region(unsigned x, unsigned y, unsigned width, unsigned height,
                          const void *pixels);
/* Keep the pixel buffer intact until lcd_bus_wait() or the next transfer. */
bool ili9488_write_region_async(unsigned x, unsigned y, unsigned width, unsigned height,
                                const void *pixels);

#endif
