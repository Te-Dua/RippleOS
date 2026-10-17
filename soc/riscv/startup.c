/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * RISC-V QEMU startup code for PebbleOS
 *
 * This replaces startup_cortex_m.c / startup_qemu.c for the RISC-V target.
 * On RISC-V there is no hardware vector table like ARM's — instead the CPU
 * jumps to a fixed reset address (0x80000000 on QEMU virt machine).
 * We place _start there via the linker script.
 */

#include <stdint.h>
#include <string.h>

#include <pbl/kernel/compiler.h>

// Symbols defined in the linker script
extern uint8_t __data_load_start[];
extern uint8_t __data_start[];
extern uint8_t __data_end[];
extern uint8_t __bss_start[];
extern uint8_t __bss_end[];
extern uint8_t _estack[];

extern int main(void);
//! The kernel's trap vector table; see kernel/arch/riscv/context.S.
extern char pbl_riscv_vectors[];

// RISC-V QEMU virt UART at 0x10000000
#define QEMU_VIRT_UART0 ((volatile uint8_t *)0x10000000)

static void early_uart_puts(const char *s) {
  while (*s) {
    *QEMU_VIRT_UART0 = *s++;
  }
}

// C startup — copy .data, zero .bss, call main
[[noreturn]] void prv_startup(void) {
  early_uart_puts("\r\n[PebbleOS RISC-V] _start -> prv_startup\r\n");

  // Copy initialized data from Flash to RAM
  memcpy(__data_start, __data_load_start, __data_end - __data_start);

  // Zero out uninitialized data
  memset(__bss_start, 0, __bss_end - __bss_start);

  // Vectored mode: every slot of the table enters the kernel's one trap entry.
  __asm volatile("csrw mtvec, %0" :: "r"((uintptr_t)pbl_riscv_vectors | 1u));

  early_uart_puts("[PebbleOS RISC-V] Entering main()\r\n");

  main();

  early_uart_puts("[PebbleOS RISC-V] main() returned!\r\n");
  while (1) {}
}

// _start — first instruction the CPU executes on RISC-V QEMU
// Placed in .isr_vector so the linker puts it at 0x80000000
[[noreturn]] PBL_NAKED PBL_SECTION(".isr_vector") void _start(void) {
  __asm volatile(
    // Set up stack pointer
    "la sp, _estack          \n"
    // Jump to C startup
    "call prv_startup         \n"
    // Should never return
    "1: j 1b                  \n"
  );
}
