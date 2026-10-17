/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Symbols esp-hal expects that our filtered ROM script does not carry, for the
 * ESP32-C6. The C3's copy is next to this one; every address below differs,
 * and reusing the C3's would call into unrelated ROM code.
 *
 * ROM addresses are from
 * esp-hal/esp-rom-sys/ld/esp32c6/rom/{esp32c6.rom.ld,additional.ld}, which is
 * the authoritative list for this part -- not from the C3 by analogy.
 */

/* esp32c6.rom.ld. ets_update_cpu_frequency moves; rtc_get_reset_reason
 * happens to sit at the same address on both parts. */
ets_update_cpu_frequency = 0x40000048;
rtc_get_reset_reason = 0x40000018;
/* libphy.a reaches for these two: ets_delay_us all over the analog front end,
 * and ets_clk_get_xtal_freq from rtc_clk_xtal_freq_get(). */
ets_delay_us = 0x40000040;
ets_clk_get_xtal_freq = 0x400006c4;

/* additional.ld. In the C6's single SRAM window rather than the C3's
 * separate data RAM, which is why this is 0x4087.. and not 0x3fcd... */
syscall_table_ptr = 0x4087ffd4;

/*
 * No esp_rom_regi2c_* aliases here, unlike the C3.
 *
 * The C3's rom.api.ld provides them over rom_i2c_readReg/writeReg; the C6's
 * does not provide them at all, and its ROM spells the underlying routines
 * rom_chip_i2c_readReg/writeReg (0x400012b8 / 0x400012c0) instead. esp-hal
 * appears to reach the analog master directly on this part. If the link asks
 * for them, alias them to those two rather than inventing addresses.
 */

/*
 * Region markers esp-riscv-rt would normally define. PebbleOS supplies its own
 * layout and esp-hal only uses these on paths we never take, so they point at
 * kernel RAM rather than being left dangling.
 *
 * One window here: 512K of HP SRAM at 0x40800000, against the C3's split
 * 0x3fc80000 data RAM and 0x40380000 instruction RAM. So the pairs below
 * collapse onto the one range instead of straddling two.
 */
PROVIDE(_data_start = 0x40800000);
PROVIDE(_noinit_end = 0x40800000);
PROVIDE(_rwtext_start = 0x40800000);
PROVIDE(_rwtext_end = 0x40800000);
/* esp-hal range-checks the stack pointer against these. PebbleOS puts task
 * stacks on the kernel heap, so span the whole window rather than describe a
 * single stack; high address first, as on the C3. */
PROVIDE(_stack_start_cpu0 = 0x40880000);
PROVIDE(_stack_end_cpu0 = 0x40800000);
PROVIDE(__stack_chk_guard = 0x40800000);
