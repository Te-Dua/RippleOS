/*
 * SPDX-FileCopyrightText: 2026 Core Devices LLC
 * SPDX-License-Identifier: Apache-2.0
 *
 * The ROM checks for the direct-boot magic at flash offset 0 and jumps to
 * offset 8, so this has to be the first thing in the image.
 */

    /* ESP32-C6 Direct Boot: magic + _start at flash offset 0 */
    .direct_boot : {
        ASSERT(. == ORIGIN(BOOT_HEADER), "Error: Direct boot header not at CONFIG_FLASH_BASE");
        KEEP(*(.direct_boot))
        KEEP(*(.boot_entry))
    } >BOOT_HEADER

    /* Initialised data belonging to the Espressif blobs. Without an explicit
     * placement these are orphans and the linker drops them on top of
     * .kernel_ro_bss -- the C3's uninitialised-.dram1 crash. Must come before
     * fw_common.ld's sections so it claims the bottom of RAM. */
    .dram1 : ALIGN(4) {
        __dram1_start = .;
        *(.dram1 .dram1.*)
        . = ALIGN(4);
        __dram1_end = .;
    } >RAM AT>FLASH
    __dram1_load_start = LOADADDR(.dram1);
    __dram1_size = __dram1_end - __dram1_start;

    /* Stored in flash, copied to SRAM at startup. */
    .iram : ALIGN(4) {
        __iram_start = .;
        *(.iram1 .iram1.*)
        *(.iram.text .iram.text.*)
        /* Dictation's encoder; from flash it starved the app task. */
        *libspeex.a:*(.text .text.*)
        /* esp-radio marks its link-layer ISR #[ram], which lands here. Left
         * unplaced it becomes an orphan and faults the moment the radio
         * raises its first interrupt. */
        *(.rwtext .rwtext.*)
        . = ALIGN(4);
        __iram_end = .;
    } >IRAM AT>FLASH
    __iram_load_start = LOADADDR(.iram);
    /* One unified SRAM window on this chip, so the instruction-bus address of
     * a byte IS its data-bus address. The C3 subtracted 0x700000 here. */
    __iram_data_start = __iram_start;
    __iram_size = __iram_end - __iram_start;
