/* STM32H743VIT6: Flash, CPU-local DTCM, and D2 SRAM1/SRAM2. */
MEMORY
{
    rom (rx)  : ORIGIN = 0x08000000, LENGTH = 2048K
    ram (rwx) : ORIGIN = 0x20000000, LENGTH = 128K
    dma_ram (rw) : ORIGIN = 0x30000000, LENGTH = 128K
    sram2 (rw) : ORIGIN = 0x30020000, LENGTH = 128K
    axi_ram (rw) : ORIGIN = 0x24000000, LENGTH = 512K
}

INCLUDE cortex-m-generic.ld

/* Not initialized by startup: enable SRAM1 and render before reading/sending.
 * D-cache stays disabled, so the CPU and DMA see the same framebuffer data.
 */
SECTIONS
{
    .framebuffers (NOLOAD) : ALIGN(32) {
        *(.framebuffers*)
        . = ALIGN(32);
    } >dma_ram
    .sram2 (NOLOAD) : ALIGN(32) {
        *(.sram2*)
    } >sram2
    .axi_buffers (NOLOAD) : ALIGN(32) {
        *(.axi_buffers*)
    } >axi_ram
}

/* Keep at least 4 KiB free for the stack. No heap is used by the example. */
ASSERT(end <= _stack - 4096, "DTCM overflow: less than 4 KiB left for stack")
