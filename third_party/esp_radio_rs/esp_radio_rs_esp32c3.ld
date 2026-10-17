/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Symbols esp-hal expects that our filtered ROM script does not carry.
 *
 * esp_hal::init() populates the CPU clock cache that esp-radio checks before
 * it will start the radio, and that pulls in ROM clock/regi2c helpers. The
 * remainder are region markers esp-riscv-rt would normally define; PebbleOS
 * supplies its own layout, and esp-hal only uses these on paths we never take,
 * so they are pointed at our kernel RAM rather than left dangling.
 */

ets_update_cpu_frequency = 0x40000588;
rom_i2c_writeReg = 0x4000195c;
rtc_get_reset_reason = 0x40000018;
syscall_table_ptr = 0x3fcdffe0;
rom_i2c_readReg = 0x40001954;
PROVIDE(esp_rom_regi2c_read = rom_i2c_readReg);
PROVIDE(esp_rom_regi2c_write = rom_i2c_writeReg);

PROVIDE(_data_start = 0x3fc80000);
PROVIDE(_noinit_end = 0x3fc80000);
PROVIDE(_rwtext_start = 0x40380000);
PROVIDE(_rwtext_end = 0x40380000);
/* esp-hal range-checks the stack pointer against these. PebbleOS puts task
 * stacks on the kernel heap, so span the whole data RAM rather than describe a
 * single stack. */
PROVIDE(_stack_start_cpu0 = 0x3fcd0000);
PROVIDE(_stack_end_cpu0 = 0x3fc80000);
PROVIDE(__stack_chk_guard = 0x3fc80000);
