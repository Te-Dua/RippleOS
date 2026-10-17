/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Trap entry and the context switch.
 *
 * The ESP32-C3 forces vectored mtvec (bits[1:0] are read-only 01), so mtvec
 * points at a 32-entry table, one slot per CPU interrupt line. mcause still
 * carries the cause in vectored mode, so every slot lands on the same entry
 * point and the C side decides what happened.
 *
 * A trap pushes the full caller- and callee-saved set on the interrupted
 * thread's own stack -- there is no separate exception stack on this core --
 * and parks the resulting sp in pbl_cur->backend.sp. backend.sp is the first
 * member of struct pbl_thread, so the thread pointer doubles as a pointer to
 * its saved sp.
 */

#include "context.h"

  .section .iram.text, "ax"
  .align 4

/* ---- the vector table mtvec points at -------------------------------- */

/*
 * 256-byte aligned, and it must be: the C3 masks the low bits of whatever is
 * written to mtvec, so a table linked anywhere else leaves mtvec pointing
 * short of it and the first trap executes whatever precedes the table. That
 * fails as an illegal instruction at the vector base, which traps again --
 * and because it depends on the link address, it moves as unrelated code
 * changes size.
 */
  .balign 256
  .global pbl_riscv_vectors
  .type pbl_riscv_vectors, @function
pbl_riscv_vectors:
  .option push
  .option norvc              /* every slot must be exactly four bytes */
  .rept 32
  j     pbl_riscv_trap_entry
  .endr
  .option pop
  .size pbl_riscv_vectors, . - pbl_riscv_vectors

/* ---- save / restore -------------------------------------------------- */

.macro SAVE_CONTEXT
  addi  sp, sp, -CTX_SIZE
  sw    x1,  CTX_RA*4(sp)
  sw    x5,  CTX_T0*4(sp)
  sw    x6,  CTX_T1*4(sp)
  sw    x7,  CTX_T2*4(sp)
  sw    x8,  CTX_S0*4(sp)
  sw    x9,  CTX_S1*4(sp)
  sw    x10, CTX_A0*4(sp)
  sw    x11, CTX_A1*4(sp)
  sw    x12, CTX_A2*4(sp)
  sw    x13, CTX_A3*4(sp)
  sw    x14, CTX_A4*4(sp)
  sw    x15, CTX_A5*4(sp)
  sw    x16, CTX_A6*4(sp)
  sw    x17, CTX_A7*4(sp)
  sw    x18, CTX_S2*4(sp)
  sw    x19, CTX_S3*4(sp)
  sw    x20, CTX_S4*4(sp)
  sw    x21, CTX_S5*4(sp)
  sw    x22, CTX_S6*4(sp)
  sw    x23, CTX_S7*4(sp)
  sw    x24, CTX_S8*4(sp)
  sw    x25, CTX_S9*4(sp)
  sw    x26, CTX_S10*4(sp)
  sw    x27, CTX_S11*4(sp)
  sw    x28, CTX_T3*4(sp)
  sw    x29, CTX_T4*4(sp)
  sw    x30, CTX_T5*4(sp)
  sw    x31, CTX_T6*4(sp)
  csrr  t0, mstatus
  sw    t0, CTX_MSTATUS*4(sp)
  csrr  t0, mepc
  sw    t0, CTX_MEPC*4(sp)
.endm

.macro RESTORE_CONTEXT
  lw    t0, CTX_MSTATUS*4(sp)
  csrw  mstatus, t0
  lw    t0, CTX_MEPC*4(sp)
  csrw  mepc, t0
  lw    x1,  CTX_RA*4(sp)
  lw    x5,  CTX_T0*4(sp)
  lw    x6,  CTX_T1*4(sp)
  lw    x7,  CTX_T2*4(sp)
  lw    x8,  CTX_S0*4(sp)
  lw    x9,  CTX_S1*4(sp)
  lw    x10, CTX_A0*4(sp)
  lw    x11, CTX_A1*4(sp)
  lw    x12, CTX_A2*4(sp)
  lw    x13, CTX_A3*4(sp)
  lw    x14, CTX_A4*4(sp)
  lw    x15, CTX_A5*4(sp)
  lw    x16, CTX_A6*4(sp)
  lw    x17, CTX_A7*4(sp)
  lw    x18, CTX_S2*4(sp)
  lw    x19, CTX_S3*4(sp)
  lw    x20, CTX_S4*4(sp)
  lw    x21, CTX_S5*4(sp)
  lw    x22, CTX_S6*4(sp)
  lw    x23, CTX_S7*4(sp)
  lw    x24, CTX_S8*4(sp)
  lw    x25, CTX_S9*4(sp)
  lw    x26, CTX_S10*4(sp)
  lw    x27, CTX_S11*4(sp)
  lw    x28, CTX_T3*4(sp)
  lw    x29, CTX_T4*4(sp)
  lw    x30, CTX_T5*4(sp)
  lw    x31, CTX_T6*4(sp)
  addi  sp, sp, CTX_SIZE
.endm

/* ---- trap entry ------------------------------------------------------ */

  .global pbl_riscv_trap_entry
  .type pbl_riscv_trap_entry, @function
pbl_riscv_trap_entry:
  /* The context always lands on the stack that was interrupted: it has to
   * travel with that thread. s1 remembers it, and is itself in the frame, so
   * clobbering it here costs nothing. */
  SAVE_CONTEXT
  mv    s1, sp

  la    t2, g_riscv_isr_depth
  lw    t3, 0(t2)
  bnez  t3, 2f                 /* nested: already on the interrupt stack */

  /* Park this thread's sp where the scheduler and the debug walk expect it.
   * Only the outermost trap does this -- a nested frame lives on the
   * interrupt stack and is none of the thread's business. */
  la    t0, pbl_cur
  lw    t1, 0(t0)
  beqz  t1, 1f                 /* no current thread yet: nothing to park */
  sw    sp, 0(t1)              /* pbl_cur->backend.sp */
1:
  /* Move off the thread's stack. Cortex-M takes interrupts on MSP; this core
   * has one stack pointer, so without this every trap nests onto whatever
   * thread it interrupted -- and those stacks are sized for a port whose
   * handlers do not use them. Overflowing one lands in the kernel's globals
   * just below it. */
  la    sp, pbl_riscv_isr_stack_top
2:

  /*
   * Dispatch. pbl_riscv_trap_c() returns non-zero if a switch is due.
   *
   * Called indirectly: this code runs from IRAM and the C sits in flash,
   * about 32 MB away, which a jal (+/-1 MB) cannot reach.
   */
  csrr  a0, mcause
  mv    a1, s1                 /* the saved frame; C cannot recover it itself */
  la    t0, pbl_riscv_trap_c
  jalr  ra, t0, 0
  /* Non-zero is the stack pointer of the thread to run next. */
  beqz  a0, 3f
  mv    s1, a0
3:
  mv    sp, s1
  RESTORE_CONTEXT
  mret
  .size pbl_riscv_trap_entry, . - pbl_riscv_trap_entry

/* ---- first thread ---------------------------------------------------- */

/*
 * Enters pbl_cur with the context arch_thread_init() fabricated. Never
 * returns: the mret lands on the thread's entry point.
 */
  .global pbl_riscv_start_first
  .type pbl_riscv_start_first, @function
pbl_riscv_start_first:
  la    t0, pbl_cur
  lw    t1, 0(t0)
  lw    sp, 0(t1)
  RESTORE_CONTEXT
  mret
  .size pbl_riscv_start_first, . - pbl_riscv_start_first

/* ---- the interrupt stack -------------------------------------------- */

  .section .bss, "aw", @nobits
  .balign 16
  .global pbl_riscv_isr_stack
pbl_riscv_isr_stack:
  .space 4096
  .global pbl_riscv_isr_stack_top
pbl_riscv_isr_stack_top:
