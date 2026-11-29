#include "mcu_temperature.h"
#include "board.h"

#include <libopencm3/cm3/common.h>
#include <libopencm3/stm32/memorymap.h>
#include <libopencm3/stm32/rcc.h>

/* STM32H743 ADC3 (RM0433). libopencm3 has no ADC driver for this family. */
#define ADC3_ISR   MMIO32(ADC3_BASE + 0x00U)
#define ADC3_CR    MMIO32(ADC3_BASE + 0x08U)
#define ADC3_SMPR2 MMIO32(ADC3_BASE + 0x18U)
#define ADC3_PCSEL MMIO32(ADC3_BASE + 0x1cU)
#define ADC3_SQR1  MMIO32(ADC3_BASE + 0x30U)
#define ADC3_DR    MMIO32(ADC3_BASE + 0x40U)
#define ADC3_CCR   MMIO32(ADC3_BASE + 0x308U)

#define ADC_ENABLE         (1U << 0)
#define ADC_START          (1U << 2)
#define ADC_REGULATOR      (1U << 28)
#define ADC_CALIBRATE      (1U << 31)
#define ADC_CAL_LINEARITY  (1U << 16)
#define ADC_READY          (1U << 0)
#define ADC_END_SEQUENCE   (1U << 3)
#define ADC_ASYNC_DIV16    (7U << 18)
#define ADC_ENABLE_VREF    (1U << 22)
#define ADC_ENABLE_TEMP    (1U << 23)
#define ADC_CLOCK_MASK     (3U << 16)
#define ADC_CLOCK_PER      (2U << 16)
/* Offset and linearity calibration took about 84 ms at this ADC clock. */
#define ADC_CALIBRATION_TIMEOUT_MS 200U

#define TEMP_CAL_LOW       MMIO16(0x1ff1e820U)
#define TEMP_CAL_HIGH      MMIO16(0x1ff1e840U)
#define VREF_CAL           MMIO16(0x1ff1e860U)

enum { TEMP_CHANNEL = 18, VREF_CHANNEL = 19 };

static bool available;

static bool wait_adc(volatile uint32_t *reg, uint32_t mask, uint32_t value,
                     uint32_t timeout_ms)
{
    const uint32_t start = board_millis();
    while ((*reg & mask) != value) {
        if (board_millis() - start >= timeout_ms) { return false; }
    }
    return true;
}

void mcu_temperature_init(void)
{
    available = false;
    rcc_periph_clock_enable(RCC_ADC3);
    rcc_periph_reset_pulse(RST_ADC3);
    /* board_init leaves HSI at 64 MHz and per_ck sourced from HSI. */
    RCC_D3CCIPR = (RCC_D3CCIPR & ~ADC_CLOCK_MASK) | ADC_CLOCK_PER;
    ADC3_CCR = ADC_ASYNC_DIV16 | ADC_ENABLE_TEMP | ADC_ENABLE_VREF;
    ADC3_CR = ADC_REGULATOR; /* Exit deep power-down. */
    board_delay_ms(2);
    ADC3_CR |= ADC_CALIBRATE | ADC_CAL_LINEARITY;
    if (wait_adc(&ADC3_CR, ADC_CALIBRATE, 0, ADC_CALIBRATION_TIMEOUT_MS)) {
        board_delay_ms(2);
        ADC3_ISR = ADC_READY;
        ADC3_CR |= ADC_ENABLE;
        available = wait_adc(&ADC3_ISR, ADC_READY, ADC_READY, 5);
    }
    if (available) {
        /* 16-bit single conversions (reset settings), 810.5 cycles per sample. */
        ADC3_SMPR2 = (7U << 24) | (7U << 27);
        ADC3_PCSEL = (1U << TEMP_CHANNEL) | (1U << VREF_CHANNEL);
    } else {
        rcc_periph_reset_pulse(RST_ADC3);
        rcc_periph_clock_disable(RCC_ADC3);
    }
}

static bool sample_adc(unsigned channel, unsigned *sample)
{
    if ((ADC3_CR & ADC_START) != 0U) { return false; }
    ADC3_SQR1 = channel << 6;
    ADC3_ISR = ADC_END_SEQUENCE;
    ADC3_CR |= ADC_START;
    if (!wait_adc(&ADC3_ISR, ADC_END_SEQUENCE, ADC_END_SEQUENCE, 2)) { return false; }
    *sample = (uint16_t)ADC3_DR;
    return true;
}

bool mcu_temperature_read(int *celsius)
{
    unsigned reference, temperature;
    if (!available || !sample_adc(VREF_CHANNEL, &reference) || reference == 0 ||
        !sample_adc(TEMP_CHANNEL, &temperature)) {
        return false;
    }

    const unsigned vref_cal = VREF_CAL;
    const int cal_low = TEMP_CAL_LOW, cal_high = TEMP_CAL_HIGH;
    if (vref_cal == 0 || vref_cal == UINT16_MAX ||
        cal_low == 0 || cal_low == UINT16_MAX ||
        cal_high == 0 || cal_high == UINT16_MAX || cal_high == cal_low) {
        return false;
    }
    const unsigned normalized = temperature * vref_cal / reference;
    if (normalized > UINT16_MAX) { return false; }
    const unsigned revision = MMIO32(DBGMCU_BASE) >> 16;
    const int cal_span = revision <= 0x1003U ? 80 : 100;
    *celsius = 30 + ((int)normalized - cal_low) * cal_span / (cal_high - cal_low);
    return true;
}
