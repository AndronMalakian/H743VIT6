#include "board.h"

#include <libopencm3/cm3/scb.h>
#include <libopencm3/cm3/dwt.h>
#include <libopencm3/cm3/systick.h>
#include <libopencm3/cm3/vector.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/flash.h>
#include <libopencm3/stm32/pwr.h>

#define LED_PORT GPIOE
#define LED_PIN GPIO3

static volatile uint32_t uptime_ms;

void sys_tick_handler(void)
{
    ++uptime_ms;
}

static void clock_setup(void)
{
    static const struct rcc_pll_config clock = {
        .sysclock_source = RCC_PLL,
        .pll_source = RCC_PLLCKSELR_PLLSRC_HSE,
        .hse_frequency = 25000000U,
        /* 25 / 5 * 192 = 960 MHz VCO, P /2 = 480 MHz, Q /20 = 48 MHz. */
        .pll1 = {.divm = 5, .divn = 192, .divp = 2, .divq = 20, .divr = 2},
#if defined(LCD_SPI4_USE_PLL2Q) || (defined(LCD_SPI_MHZ) && LCD_SPI_MHZ > 60)
        /* HSE /5, VCO at eight times SCK, PLL2Q /4, then SPI4 /2. */
        .pll2 = {.divm = 5, .divn = LCD_SPI_MHZ * 8 / 5, .divq = 4},
#endif
        .core_pre = 0,
        .hpre = RCC_D1CFGR_D1HPRE_DIV2,
        .ppre1 = RCC_D2CFGR_D2PPRE_DIV2,
        .ppre2 = RCC_D2CFGR_D2PPRE_DIV2,
        .ppre3 = RCC_D1CFGR_D1PPRE_DIV2,
        .ppre4 = RCC_D3CFGR_D3PPRE_DIV2,
        .flash_waitstates = 4,
        .voltage_scale = PWR_VOS_SCALE_0,
        .power_mode = PWR_SYS_LDO
    };

    /* First reach VOS1 and wait for it, before enabling VOS0 overdrive.
     * 480 MHz/VOS0 requires rev V silicon (verified IDCODE 0x20036450).
     */
    pwr_set_mode(PWR_SYS_LDO, 0);
    pwr_set_vos_scale(PWR_VOS_SCALE_1);
    /* RM0433: 240 MHz AXI, VOS0 -> 4 wait states and WRHIGHFREQ = 2.
     * Apply before raising the clock; rcc_clock_setup_pll preserves WRHIGHFREQ.
     */
    FLASH_ACR = (FLASH_ACR & ~((FLASH_ACR_WRHIGHFREQ_MASK << FLASH_ACR_WRHIGHFREQ_SHIFT) |
                              FLASH_ACR_LATENCY_MASK)) |
                (2U << FLASH_ACR_WRHIGHFREQ_SHIFT) | 4U;
    while ((FLASH_ACR & FLASH_ACR_LATENCY_MASK) != 4U) {}
    rcc_clock_setup_pll(&clock);

    /* Code/tables live in Flash, CPU data/stack in DTCM, DMA buffers in SRAM1.
     * I-cache accelerates instruction fetch. D-cache stays off for DMA coherence.
     */
    __asm__ volatile ("dsb; isb" ::: "memory");
    SCB_ICIALLU = 0;
    __asm__ volatile ("dsb; isb" ::: "memory");
    SCB_CCR |= SCB_CCR_IC;
    __asm__ volatile ("dsb; isb" ::: "memory");
}

void board_init(void)
{
    SCB_VTOR = 0x08000000U;
    clock_setup();
    rcc_periph_clock_enable(RCC_SRAM1);
#ifdef LCD_TACHOMETER_RGB666
    rcc_periph_clock_enable(RCC_SRAM2);
#endif

    rcc_periph_clock_enable(RCC_GPIOE);
    /* WeAct user LED E3: PE3, active high. Set its latch before output mode. */
    gpio_clear(LED_PORT, LED_PIN);
    gpio_mode_setup(LED_PORT, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, LED_PIN);
    gpio_set_output_options(LED_PORT, GPIO_OTYPE_PP, GPIO_OSPEED_2MHZ, LED_PIN);

    rcc_periph_clock_enable(RCC_GPIOC);
    gpio_mode_setup(GPIOC, GPIO_MODE_INPUT, GPIO_PUPD_PULLDOWN, GPIO13);

    systick_set_clocksource(STK_CSR_CLKSOURCE_AHB);
    systick_set_reload(BOARD_CORE_CLOCK_HZ / 1000U - 1U);
    systick_clear();
    systick_interrupt_enable();
    systick_counter_enable();

    DWT_LAR = CORESIGHT_LAR_KEY;
    (void)dwt_enable_cycle_counter();
}

uint32_t board_cycles(void)
{
    return DWT_CYCCNT;
}

bool board_button_pressed(void)
{
    return gpio_get(GPIOC, GPIO13) != 0;
}

uint32_t board_millis(void)
{
    return uptime_ms;
}

void board_delay_ms(uint32_t duration_ms)
{
    const uint32_t start_ms = board_millis();
    /* Unsigned subtraction also handles the 32-bit tick counter wrapping. */
    while ((uint32_t)(board_millis() - start_ms) < duration_ms) {
        __asm__ volatile ("wfi" ::: "memory");
    }
}
