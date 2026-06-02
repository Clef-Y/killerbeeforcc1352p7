/* cc1352p7_gcc.lds — GNU LD linker script for TI CC1352P7-1
 *
 * Symbol names match what TI's startup_gcc.c expects:
 *   _data, _edata   — .data section start/end in SRAM
 *   _ldata          — .data section load address in flash
 *   _bss, _ebss     — .bss section start/end in SRAM
 *   _estack         — top of stack (initial SP in vector table)
 *   ResetISR        — entry point (capital R)
 *
 * Memory layout per CC1352P7 datasheet (SWRS239):
 *   FLASH:     704 KB at 0x00000000-0x000AFFFF
 *   CCFG:      88 bytes at 0x000AFFA8-0x000AFFFF
 *   SRAM:      144 KB at 0x20000000-0x20023FFF
 *   GPRAM:     8 KB at 0x11000000 (cache-backed, optional)
 */

MEMORY
{
    FLASH      (rx)  : ORIGIN = 0x00000000, LENGTH = 0x000AFFA8
    FLASH_CCFG (rx)  : ORIGIN = 0x000AFFA8, LENGTH = 0x00000058
    SRAM       (rwx) : ORIGIN = 0x20000000, LENGTH = 0x00024000
    GPRAM      (rwx) : ORIGIN = 0x11000000, LENGTH = 0x00002000
}

ENTRY(ResetISR)

SECTIONS
{
    .resetVecs :
    {
        KEEP(*(.resetVecs))
        KEEP(*(.vectors))
    } > FLASH

    .text :
    {
        CREATE_OBJECT_SYMBOLS
        *(.text*)
        *(.rodata*)
        *(.glue_7 .glue_7t)
        *(.eh_frame)
        . = ALIGN(8);
    } > FLASH

    .ARM.exidx :
    {
        __exidx_start = .;
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
        __exidx_end = .;
    } > FLASH

    .ARM.extab :
    {
        *(.ARM.extab* .gnu.linkonce.armextab.*)
    } > FLASH

    .init_array :
    {
        PROVIDE_HIDDEN (__init_array_start = .);
        KEEP (*(SORT(.init_array.*)))
        KEEP (*(.init_array*))
        PROVIDE_HIDDEN (__init_array_end = .);
    } > FLASH

    .fini_array :
    {
        PROVIDE_HIDDEN (__fini_array_start = .);
        KEEP (*(SORT(.fini_array.*)))
        KEEP (*(.fini_array*))
        PROVIDE_HIDDEN (__fini_array_end = .);
    } > FLASH

    .ccfg :
    {
        KEEP(*(.ccfg))
    } > FLASH_CCFG

    /* RAM interrupt vector table — must be 256-byte aligned for VTOR.
     * Populated at runtime by HwiPCC26X2 before any interrupt is enabled. */
    .ramVecs (NOLOAD) : ALIGN(256)
    {
        KEEP(*(.ramVecs))
    } > SRAM

    /*
     * UDMACC26XX_CONFIG_BASE must match the value in ti/drivers/dma/UDMACC26XX.h.
     * Must be 1024-byte aligned.  DMA channel entries are 16 bytes each.
     */
    UDMACC26XX_CONFIG_BASE = 0x20001800;
    DMA_UART0_RX_CONTROL_TABLE_ENTRY_ADDRESS = (UDMACC26XX_CONFIG_BASE + 0x10);
    DMA_UART0_TX_CONTROL_TABLE_ENTRY_ADDRESS = (UDMACC26XX_CONFIG_BASE + 0x20);

    UDMACC26XX_dmaUart0RxControlTableEntry_is_placed = 0;
    .dmaUart0RxControlTableEntry DMA_UART0_RX_CONTROL_TABLE_ENTRY_ADDRESS (NOLOAD) :
        AT (DMA_UART0_RX_CONTROL_TABLE_ENTRY_ADDRESS) { *(.dmaUart0RxControlTableEntry) } > SRAM

    UDMACC26XX_dmaUart0TxControlTableEntry_is_placed = 0;
    .dmaUart0TxControlTableEntry DMA_UART0_TX_CONTROL_TABLE_ENTRY_ADDRESS (NOLOAD) :
        AT (DMA_UART0_TX_CONTROL_TABLE_ENTRY_ADDRESS) { *(.dmaUart0TxControlTableEntry) } > SRAM

    /* .data: lives in SRAM at runtime, loaded from flash by ResetISR */
    .data :
    {
        _ldata = LOADADDR(.data);
        _data = .;
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } > SRAM AT > FLASH

    .bss (NOLOAD) :
    {
        _bss = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > SRAM

    .heap (NOLOAD) :
    {
        __heap_start__ = .;
        end = __heap_start__;
        _end = end;
        __end = end;
        KEEP(*(.heap))
        . = ORIGIN(SRAM) + LENGTH(SRAM) - 0x1000;   /* reserve 4 KB stack */
        __heap_end__ = .;
        __HeapLimit = __heap_end__;
    } > SRAM

    .stack (NOLOAD) : ALIGN(8)
    {
        _stack_bot = .;
        . = ORIGIN(SRAM) + LENGTH(SRAM);
        _estack = .;
        _stack_top = .;
        __StackTop = .;
        __StackLimit = _stack_bot;
    } > SRAM
}
