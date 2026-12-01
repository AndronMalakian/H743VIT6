#include "lcd_bus.h"
#include "board.h"

#include <stddef.h>
#include <libopencm3/cm3/common.h>
#include <libopencm3/stm32/gpio.h>
#include <libopencm3/stm32/memorymap.h>
#include <libopencm3/stm32/rcc.h>
#include <libopencm3/stm32/dma.h>
#include <libopencm3/stm32/dmamux.h>

/* STM32H743 SPI v3 (RM0433). The pinned libopencm3 SPI API uses the
 * incompatible v2 register layout, so keep the v3 transport local here.
 * Register offsets/bits checked against ST's stm32h743xx.h.
 */
#define H7_SPI_CR1   MMIO32(SPI4_BASE + 0x00U)
#define H7_SPI_CR2   MMIO32(SPI4_BASE + 0x04U)
#define H7_SPI_CFG1  MMIO32(SPI4_BASE + 0x08U)
#define H7_SPI_CFG2  MMIO32(SPI4_BASE + 0x0cU)
#define H7_SPI_SR    MMIO32(SPI4_BASE + 0x14U)
#define H7_SPI_IFCR  MMIO32(SPI4_BASE + 0x18U)
#define H7_SPI_TX8   MMIO8(SPI4_BASE + 0x20U)
#define H7_SPI_TX16  MMIO16(SPI4_BASE + 0x20U)
#define CR1_SPE     (1U << 0)
#define CR1_CSTART  (1U << 9)
#define CR1_SSI     (1U << 12)
#define CFG2_TXONLY (1U << 17)
#define CFG2_MASTER (1U << 22)
#define CFG2_SSM    (1U << 26)
#define CFG2_AFCNTR (1U << 31)
#define CFG1_TXDMAEN (1U << 15)
#define SR_TXP      (1U << 1)
#define SR_EOT      (1U << 3)
#define SR_ERRORS   ((1U << 5) | (1U << 6) | (1U << 7) | (1U << 8) | (1U << 9))
#define IFCR_CLEAR  0x0ff8U
#define TRANSFER_TIMEOUT_MS 100U
#define ONBOARD_CS GPIO11
#define ONBOARD_BL GPIO10
#ifdef LCD_EXTERNAL
#define LCD_CS GPIO7
#define LCD_DC GPIO8
#define LCD_RST GPIO9
#define LCD_BL GPIO15
#else
#define LCD_CS ONBOARD_CS
#define LCD_DC GPIO13
#define LCD_BL ONBOARD_BL
#endif

#ifdef LCD_ILI9488
#if defined(LCD_ILI9488_SPI_DIV2)
#define SPI_BAUD_PRESCALER 0U /* 120 or 150 MHz PLL2Q, divided by 2. */
#define SPI_GPIO_SPEED GPIO_OSPEED_100MHZ
#elif defined(LCD_ILI9488_SPI_DIV16)
#define SPI_BAUD_PRESCALER 3U /* 120 MHz / 16 */
#define SPI_GPIO_SPEED GPIO_OSPEED_25MHZ
#else
#define SPI_BAUD_PRESCALER 2U /* 120 MHz / 8 */
#define SPI_GPIO_SPEED GPIO_OSPEED_25MHZ
#endif
#if defined(LCD_SPI_MHZ) && LCD_SPI_MHZ > 60
#define SPI_COMMAND_PRESCALER 5U /* 150 MHz / 64 */
#else
#define SPI_COMMAND_PRESCALER 4U /* 120 MHz / 32 */
#endif
#else
#if LCD_SPI_MHZ >= 60
#define SPI_BAUD_PRESCALER 0U
#elif LCD_SPI_MHZ == 30
#define SPI_BAUD_PRESCALER 1U
#elif LCD_SPI_MHZ == 15
#define SPI_BAUD_PRESCALER 2U
#else
#error "Unsupported LCD_SPI_MHZ"
#endif
#ifdef LCD_EXTERNAL
/* Give commands some extra margin on header wires. Pixel DMA stays at full speed. */
#if LCD_SPI_MHZ > 60
#define SPI_COMMAND_PRESCALER 5U /* PLL2Q / 64 */
#else
#define SPI_COMMAND_PRESCALER 4U /* 120 MHz / 32 */
#endif
#else
#define SPI_COMMAND_PRESCALER SPI_BAUD_PRESCALER
#endif
#if defined(LCD_EXTERNAL) && LCD_SPI_MHZ == 15
#define SPI_GPIO_SPEED GPIO_OSPEED_25MHZ
#else
#define SPI_GPIO_SPEED GPIO_OSPEED_100MHZ
#endif
#endif

static bool dma_active;
static uint32_t dma_started_ms;

bool lcd_bus_wait(void)
{
    if (!dma_active) {
        return true;
    }
    bool ok = true;
    while ((H7_SPI_SR & SR_EOT) == 0U || (DMA_LISR(DMA2) & DMA_TCIF) == 0U) {
        if ((H7_SPI_SR & SR_ERRORS) != 0U ||
            (DMA_LISR(DMA2) & (DMA_TEIF | DMA_DMEIF | DMA_FEIF)) != 0U ||
            (uint32_t)(board_millis() - dma_started_ms) >= TRANSFER_TIMEOUT_MS) {
            ok = false;
            break;
        }
    }
    ok = ok && (H7_SPI_SR & SR_ERRORS) == 0U &&
        (DMA_LISR(DMA2) & (DMA_TEIF | DMA_DMEIF | DMA_FEIF)) == 0U;
    dma_disable_stream(DMA2, DMA_STREAM0);
    /* A stream can finish its current bus access after clearing EN. */
    while ((DMA_SCR(DMA2, DMA_STREAM0) & DMA_SxCR_EN) != 0U) {}
    H7_SPI_CR1 = CR1_SSI;
    H7_SPI_CFG1 &= ~CFG1_TXDMAEN;
    H7_SPI_IFCR = IFCR_CLEAR;
    dma_clear_interrupt_flags(DMA2, DMA_STREAM0,
                             DMA_TCIF | DMA_HTIF | DMA_TEIF | DMA_DMEIF | DMA_FEIF);
    gpio_set(GPIOE, LCD_CS);
    dma_active = false;
    return ok;
}

static bool wait_flag(uint32_t flag, uint32_t started_ms)
{
    while ((H7_SPI_SR & flag) == 0U) {
        if ((H7_SPI_SR & SR_ERRORS) != 0U ||
            (uint32_t)(board_millis() - started_ms) >= TRANSFER_TIMEOUT_MS) {
            return false;
        }
    }
    return true;
}

static bool transfer(const void *data, uint16_t count, bool words)
{
    if (count == 0U) {
        return true;
    }
    const uint32_t started_ms = board_millis();
    /* Disable between transactions; EOT is required before changing DC/CS. */
    const unsigned prescaler = words ? SPI_BAUD_PRESCALER : SPI_COMMAND_PRESCALER;
    H7_SPI_CR1 = CR1_SSI;
    H7_SPI_CFG1 = (prescaler << 28) | (words ? 15U : 7U);
    H7_SPI_IFCR = IFCR_CLEAR;
    H7_SPI_CR2 = count;
    H7_SPI_CR1 = CR1_SSI | CR1_SPE;
    H7_SPI_CR1 |= CR1_CSTART;
    for (uint16_t i = 0; i < count; ++i) {
        if (!wait_flag(SR_TXP, started_ms)) {
            H7_SPI_CR1 = CR1_SSI;
            return false;
        }
        if (words) {
            H7_SPI_TX16 = ((const uint16_t *)data)[i];
        } else {
            H7_SPI_TX8 = ((const uint8_t *)data)[i];
        }
    }
    const bool complete = wait_flag(SR_EOT, started_ms) &&
                          (H7_SPI_SR & SR_ERRORS) == 0U;
    H7_SPI_CR1 = CR1_SSI;
    H7_SPI_IFCR = IFCR_CLEAR;
    return complete;
}

void lcd_bus_init(void)
{
    (void)lcd_bus_wait();
    rcc_periph_clock_enable(RCC_GPIOE);
#ifdef LCD_EXTERNAL
    /* Keep the onboard controller deselected and dark on the shared SPI bus. */
    gpio_set(GPIOE, ONBOARD_CS | ONBOARD_BL | LCD_RST);
    gpio_mode_setup(GPIOE, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE,
                    ONBOARD_CS | ONBOARD_BL | LCD_RST);
#endif
    gpio_set(GPIOE, LCD_CS | LCD_DC);
    lcd_bus_backlight(false); /* Set the inactive latch before enabling the output. */
    gpio_mode_setup(GPIOE, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, LCD_CS | LCD_DC | LCD_BL);
    gpio_set_output_options(GPIOE, GPIO_OTYPE_PP, SPI_GPIO_SPEED,
                            LCD_CS | LCD_DC | LCD_BL | GPIO12 | GPIO14);
    gpio_mode_setup(GPIOE, GPIO_MODE_AF, GPIO_PUPD_NONE, GPIO12 | GPIO14);
    gpio_set_af(GPIOE, GPIO_AF5, GPIO12 | GPIO14);
#ifdef LCD_EXTERNAL
    gpio_clear(GPIOE, LCD_RST);
    board_delay_ms(10);
    gpio_set(GPIOE, LCD_RST);
    board_delay_ms(120);
#endif

    /* APB clock source, 120 MHz after board_init(). */
    RCC_D2CCIP1R &= ~(RCC_D2CCIP1R_SPI45SEL_MASK << RCC_D2CCIP1R_SPI45SEL_SHIFT);
#if defined(LCD_SPI4_USE_PLL2Q) || (defined(LCD_SPI_MHZ) && LCD_SPI_MHZ > 60)
    RCC_D2CCIP1R |= RCC_D2CCIP1R_SPI45SEL_PLL2Q << RCC_D2CCIP1R_SPI45SEL_SHIFT;
#endif
    rcc_periph_clock_enable(RCC_SPI4);
    rcc_periph_reset_pulse(RST_SPI4);
    H7_SPI_CR1 = CR1_SSI;
    H7_SPI_CFG2 = CFG2_TXONLY | CFG2_MASTER | CFG2_SSM | CFG2_AFCNTR;

    rcc_periph_clock_enable(RCC_DMA2);
    dma_stream_reset(DMA2, DMA_STREAM0);
    dma_set_transfer_mode(DMA2, DMA_STREAM0, DMA_SxCR_DIR_MEM_TO_PERIPHERAL);
    dma_set_priority(DMA2, DMA_STREAM0, DMA_SxCR_PL_HIGH);
    dma_enable_memory_increment_mode(DMA2, DMA_STREAM0);
    /* FIFO decouples burst SRAM reads from single peripheral requests. */
    dma_enable_fifo_mode(DMA2, DMA_STREAM0);
    dma_set_fifo_threshold(DMA2, DMA_STREAM0, DMA_SxFCR_FTH_4_4_FULL);
    dma_set_memory_burst(DMA2, DMA_STREAM0, DMA_SxCR_MBURST_INCR4);
    dma_set_peripheral_address(DMA2, DMA_STREAM0, SPI4_BASE + 0x20U);
    /* DMA2 stream 0 maps to DMAMUX1 channel 8; libopencm3 API is one-based. */
    dmamux_reset_dma_channel(DMAMUX1, DMAMUX1_CHANNEL8);
    dmamux_set_dma_channel_request(DMAMUX1, DMAMUX1_CHANNEL8,
                                  DMAMUX1_CxCR_DMAREQ_ID_SPI4_TX_DMA);
}

bool lcd_bus_command(uint8_t command, const uint8_t *parameters, uint16_t count)
{
    if (!lcd_bus_wait()) { return false; }
    gpio_clear(GPIOE, LCD_CS | LCD_DC);
    bool ok = transfer(&command, 1, false);
    gpio_set(GPIOE, LCD_DC);
    if (ok && count != 0U) {
        ok = transfer(parameters, count, false);
    }
    gpio_set(GPIOE, LCD_CS);
    return ok;
}

void lcd_bus_backlight(bool enabled)
{
#ifdef LCD_EXTERNAL_BL_ACTIVE_HIGH
    const bool high = enabled;
#else
    /* The WeAct backlight uses a P-channel MOSFET. */
    const bool high = !enabled;
#endif
    if (high) { gpio_set(GPIOE, LCD_BL); }
    else { gpio_clear(GPIOE, LCD_BL); }
}

bool lcd_bus_pixels(const uint16_t *pixels, uint16_t count)
{
    if (!lcd_bus_wait()) { return false; }
    gpio_clear(GPIOE, LCD_CS);
    gpio_set(GPIOE, LCD_DC);
    /* 16-bit MSB-first SPI sends RGB565 high byte first without a swap buffer. */
    const bool ok = transfer(pixels, count, true);
    gpio_set(GPIOE, LCD_CS);
    return ok;
}

static bool pixels_async(const void *pixels, uint16_t count, bool words)
{
    const uintptr_t address = (uintptr_t)pixels;
    /* DTCM cannot be read by DMA2. Restrict the API to the SRAM1 pool that
     * board_init() enables, including a bounds and alignment check.
     */
    if (dma_active || count == 0U || (address & 7U) != 0U ||
        address < 0x30000000U || address > 0x30020000U - count * (words ? 2U : 1U)) {
        return false;
    }
    __asm__ volatile ("dmb" ::: "memory");
    dma_set_memory_size(DMA2, DMA_STREAM0, words ? DMA_SxCR_MSIZE_16BIT : DMA_SxCR_MSIZE_8BIT);
    dma_set_peripheral_size(DMA2, DMA_STREAM0, words ? DMA_SxCR_PSIZE_16BIT : DMA_SxCR_PSIZE_8BIT);
    dma_set_memory_address(DMA2, DMA_STREAM0, (uint32_t)address);
    dma_set_number_of_data(DMA2, DMA_STREAM0, count);
    dma_clear_interrupt_flags(DMA2, DMA_STREAM0,
                             DMA_TCIF | DMA_HTIF | DMA_TEIF | DMA_DMEIF | DMA_FEIF);
    gpio_clear(GPIOE, LCD_CS);
    gpio_set(GPIOE, LCD_DC);
    H7_SPI_CR1 = CR1_SSI;
    H7_SPI_CFG1 = (SPI_BAUD_PRESCALER << 28) | (words ? 15U : 7U);
    H7_SPI_IFCR = IFCR_CLEAR;
    H7_SPI_CR2 = count;
    dma_started_ms = board_millis();
    dma_active = true;
    /* Arm DMA before exposing SPI requests, matching ST's SPI v3 sequence. */
    dma_enable_stream(DMA2, DMA_STREAM0);
    H7_SPI_CFG1 |= CFG1_TXDMAEN;
    H7_SPI_CR1 = CR1_SSI | CR1_SPE;
    H7_SPI_CR1 |= CR1_CSTART;
    return true;
}

bool lcd_bus_pixels_async(const uint16_t *pixels, uint16_t count)
{
    return pixels_async(pixels, count, true);
}

#ifdef LCD_EXTERNAL
bool lcd_bus_pixel_bytes_async(const void *pixels, uint16_t count)
{
    return pixels_async(pixels, count, false);
}
#endif
