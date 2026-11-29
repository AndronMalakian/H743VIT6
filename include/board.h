#ifndef BOARD_H
#define BOARD_H

#include <stdint.h>
#include <stdbool.h>

/* STM32H743 rev V: HSE 25 MHz -> PLL1 -> CPU 480 / AHB 240 / APB 120 MHz. */
#define BOARD_CORE_CLOCK_HZ 480000000U
#define BOARD_APB_CLOCK_HZ 120000000U

void board_init(void);
bool board_button_pressed(void);
uint32_t board_millis(void);
/* Raw DWT CPU cycles, wraps every ~8.95 s; subtract before converting to time. */
uint32_t board_cycles(void);
void board_delay_ms(uint32_t duration_ms);

#endif
