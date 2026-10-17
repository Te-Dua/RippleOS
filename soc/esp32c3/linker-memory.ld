/*
 * SPDX-FileCopyrightText: 2026 Core Devices LLC
 * SPDX-License-Identifier: Apache-2.0
 *
 * Regions this SoC needs beyond the FLASH and RAM that
 * fw/linker/memory.ld derives from the Kconfig memory symbols.
 */

MEMORY
{
    /* Instruction-bus view of the SRAM carved off below CONFIG_SRAM_BASE, for
     * code that must not be fetched over the flash cache (the BLE controller's
     * .iram1). Same physical memory as the data window, 0x700000 higher. */
    IRAM (rx) : ORIGIN = CONFIG_SRAM_BASE - CONFIG_ESP32C3_IRAM_SIZE + 0x700000,
                LENGTH = CONFIG_ESP32C3_IRAM_SIZE

    /* Direct boot header at flash offset 0. The ROM checks for the magic here
     * and jumps to offset 8. */
    BOOT_HEADER (rx) : ORIGIN = CONFIG_FLASH_BASE, LENGTH = 0x10000
}
