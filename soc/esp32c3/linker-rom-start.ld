/*
 * SPDX-FileCopyrightText: 2026 Core Devices LLC
 * SPDX-License-Identifier: Apache-2.0
 *
 * The ROM checks for the direct-boot magic at flash offset 0 and jumps to
 * offset 8, so this has to be the first thing in the image.
 */

    /* ESP32-C3 Direct Boot: magic + _start at flash offset 0 */
    .direct_boot : {
        ASSERT(. == ORIGIN(BOOT_HEADER), "Error: Direct boot header not at 0x42000000");
        KEEP(*(.direct_boot))
        KEEP(*(.boot_entry))
    } >BOOT_HEADER

    /* Initialised data belonging to the Espressif blobs. Without an explicit
     * placement these are orphans, and the linker drops them on top of
     * .kernel_ro_bss. Must come before fw_common.ld's sections so it claims
     * the bottom of RAM. */
    .dram1 : ALIGN(4) {
        __dram1_start = .;
        *(.dram1 .dram1.*)
        . = ALIGN(4);
        __dram1_end = .;
    } >RAM AT>FLASH
    __dram1_load_start = LOADADDR(.dram1);
    __dram1_size = __dram1_end - __dram1_start;

    /* Stored in flash, copied to SRAM at startup. Startup must write through
     * the data alias (__iram_data_start) -- the instruction bus is not
     * byte-writable. */
    .iram : ALIGN(4) {
        __iram_start = .;
        *(.iram1 .iram1.*)
        *(.iram.text .iram.text.*)
        /* esp-radio marks its link-layer ISR #[ram], which lands here. Left
         * unplaced it becomes an orphan and faults the moment the radio
         * raises its first interrupt. */
        *(.rwtext .rwtext.*)
        . = ALIGN(4);
        __iram_end = .;
    } >IRAM AT>FLASH
    __iram_load_start = LOADADDR(.iram);
    /* Instruction-bus address of a byte minus its data-bus address:
     * SRAM_IRAM_START 0x4037C000 - SRAM_DRAM_START 0x3FC7C000. */
    __iram_data_start = __iram_start - 0x700000;
    __iram_size = __iram_end - __iram_start;
