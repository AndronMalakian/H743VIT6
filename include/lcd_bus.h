#ifndef LCD_BUS_H
#define LCD_BUS_H

#include <stdbool.h>
#include <stdint.h>

/* Board-specific SPI4 transport. Only display.c should use this interface. */
void lcd_bus_init(void);
void lcd_bus_backlight(bool enabled);
bool lcd_bus_command(uint8_t command, const uint8_t *parameters, uint16_t count);
bool lcd_bus_pixels(const uint16_t *pixels, uint16_t count);
bool lcd_bus_pixels_async(const uint16_t *pixels, uint16_t count);
#ifdef LCD_EXTERNAL
bool lcd_bus_pixel_bytes_async(const void *pixels, uint16_t count);
#endif
bool lcd_bus_wait(void);

#endif
