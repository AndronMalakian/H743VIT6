#ifndef MCU_TEMPERATURE_H
#define MCU_TEMPERATURE_H

#include <stdbool.h>

void mcu_temperature_init(void);
bool mcu_temperature_read(int *celsius);

#endif
