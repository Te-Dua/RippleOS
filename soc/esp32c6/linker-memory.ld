/*
 * SPDX-FileCopyrightText: 2026 Core Devices LLC
 * SPDX-License-Identifier: Apache-2.0
 *
 * Regions this SoC needs beyond the FLASH and RAM that
 * fw/linker/memory.ld derives from the Kconfig memory symbols.
 */

MEMORY
{
    /* SRAM carved off below CONFIG_SRAM_BASE for code that must not be
     * fetched over the flash cache (the BLE controller's .iram1).
     *
     * Unlike the C3 there is no separate instruction-bus alias to add: the
     * C6's HP SRAM answers to one address on both buses, so this region sits
     * at the plain physical address and the +0x700000 the C3 applied here is
     * gone. linker-rom-start.ld drops the matching __iram_data_start skew. */
    IRAM (rx) : ORIGIN = CONFIG_SRAM_BASE - CONFIG_ESP32C6_IRAM_SIZE,
                LENGTH = CONFIG_ESP32C6_IRAM_SIZE

    /* Direct boot header at flash offset 0. The ROM checks for the magic here
     * and jumps to offset 8 -- same mechanism and same magic as the C3. */
    BOOT_HEADER (rx) : ORIGIN = CONFIG_FLASH_BASE, LENGTH = 0x10000
}
