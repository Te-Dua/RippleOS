/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! RV32 backend for the portable kernel.
//!
//! Simpler than the Cortex-M one in two ways: this core has no MPU, so a
//! switch writes no region registers, and it has no FPU, so there is no
//! lazy-stacking dance. What it does have is a vectored trap table and a
//! single trap entry point, so everything -- tick, peripheral interrupt,
//! yield -- arrives through pbl_riscv_trap_c().

#include <stdint.h>
#include <string.h>

#include <kernel.h>
#include "context.h"
#include "pbl/kernel/idle.h"
#include "pbl/kernel/power_stats.h"

// mstatus bits.
#define MSTATUS_MIE (1u << 3)
#define MSTATUS_MPIE (1u << 7)
#define MSTATUS_MPP_M (3u << 11)

// A thread starts in machine mode with interrupts on once mret retires.
#define INITIAL_MSTATUS (MSTATUS_MPP_M | MSTATUS_MPIE)

#define MCAUSE_INTERRUPT (1u << 31)
#define MCAUSE_CODE 0x1fu
#define MCAUSE_ECALL_M 11u

void pbl_riscv_start_first(void) __attribute__((noreturn));
extern char pbl_riscv_vectors[];

//! Routes a CPU interrupt line to its handler and calls pbl_kernel_tick_isr()
//! for whichever line carries the tick. The SoC owns both facts.
__attribute__((weak)) void pbl_riscv_soc_irq(uint32_t line) { (void)line; }

//! Called by idle on every pass, interrupts masked, whether or not it then
//! sleeps: a tick whose alarm was lost leaves idle spinning on a timeout the
//! kernel thinks is due, and the SoC can restart it from here.
__attribute__((weak)) void pbl_riscv_soc_idle_check(void) {
}

//! Reports a synchronous exception. The firmware replaces this with its own
//! handler, which dumps the fault and reboots; the default is here so the
//! kernel links on its own.
__attribute__((weak, noreturn)) void pbl_riscv_soc_fault(uint32_t mcause) {
  (void)mcause;
  for (;;) {
  }
}

//! Set when a switch would restore a stack pointer outside its thread's stack.
//! The assert below reboots before anything can print, so these are how the
//! offender is identified afterwards, over JTAG.
uintptr_t g_riscv_bad_sp;
struct pbl_thread *g_riscv_bad_thread;

//! The running thread. Defined by the arch, per kernel/arch/arch.h, so it can
//! sit where unprivileged threads may read it -- pbl_thread_current() runs
//! without privilege. Nothing on this board runs unprivileged yet, but the
//! placement is what the section is for.
struct pbl_thread *pbl_cur __attribute__((section(".kernel_unpriv_ro_bss")));

void arch_cur_set(struct pbl_thread *t) {
  pbl_cur = t;
}

// Trap nesting, so arch_in_isr() can answer without a core register for it.
// Not static: the trap entry reads it to decide whether it is the outermost
// trap, and so whether to move to the interrupt stack.
uint32_t g_riscv_isr_depth;
// Set by arch_switch_request(); consumed on the way out of a trap.
static volatile uint32_t s_switch_pending;

// ---- threads ----------------------------------------------------------------

static void prv_thread_return(void) { pbl_thread_abort(NULL); }

void arch_thread_init(struct pbl_thread *t, void (*entry)(void *), void *arg) {
  uintptr_t top = ((uintptr_t)t->stack + t->stack_size) & ~15u;
  uint32_t *ctx = (uint32_t *)(top - CTX_SIZE);
  memset(ctx, 0, CTX_SIZE);
  ctx[CTX_MSTATUS] = INITIAL_MSTATUS;
  ctx[CTX_MEPC] = (uint32_t)(uintptr_t)entry;
  ctx[CTX_A0] = (uint32_t)(uintptr_t)arg;
  // Returning from the entry function ends the thread.
  ctx[CTX_RA] = (uint32_t)(uintptr_t)prv_thread_return;
  t->backend.sp = ctx;
}

// No MPU on this core, so a thread carries no region state.
void arch_thread_regions_set(struct pbl_thread *t, const struct pbl_mpu_region *const *regions) {
  (void)t;
  (void)regions;
}

void arch_thread_aborted(struct pbl_thread *t) { (void)t; }

void arch_thread_exit(void) {
  // The switch the abort requested takes over as soon as interrupts are on.
  for (;;) {
    __asm volatile("wfi");
  }
}

// ---- interrupts -------------------------------------------------------------

bool arch_in_isr(void) { return g_riscv_isr_depth != 0u; }

bool arch_irqs_enabled(void) {
  uint32_t mstatus;
  __asm volatile("csrr %0, mstatus" : "=r"(mstatus));
  return (mstatus & MSTATUS_MIE) != 0u;
}

void arch_irq_disable(void) { __asm volatile("csrci mstatus, 8" ::: "memory"); }

void arch_irq_enable(void) {
  __asm volatile("csrsi mstatus, 8" ::: "memory");
  // This is the moment the Cortex-M port's pended PendSV fires: the kernel
  // asks for a switch under its lock and expects it once the lock drops.
  if (s_switch_pending != 0u && g_riscv_isr_depth == 0u) {
    __asm volatile("ecall" ::: "memory");
  }
}

unsigned int arch_irq_lock(void) {
  uint32_t mstatus;
  __asm volatile("csrrci %0, mstatus, 8" : "=r"(mstatus)::"memory");
  return mstatus & MSTATUS_MIE;
}

void arch_irq_unlock(unsigned int key) {
  // Only the outermost lock found interrupts enabled.
  if (key != 0u) {
    arch_irq_enable();
  }
}

bool arch_irq_is_locked(void) {
  return !arch_irqs_enabled();
}

// The heap is used from interrupts too: hold them off while it is locked.
static bool s_heap_locked;

void arch_heap_lock(void) {
  if (arch_irqs_enabled()) {
    arch_irq_disable();
    s_heap_locked = true;
  }
}

void arch_heap_unlock(void) {
  if (s_heap_locked) {
    s_heap_locked = false;
    arch_irq_enable();
  }
}

void arch_switch_request(void) {
  s_switch_pending = 1u;
  if (g_riscv_isr_depth != 0u) {
    // Already in a trap: the exit path will pick the next thread.
    return;
  }
  if (!arch_irqs_enabled()) {
    // The kernel requests switches with its lock held and drops it straight
    // afterwards. Switching now would leave the lock owner mid-critical
    // section and never unwind the nesting count, so wait for the unlock.
    return;
  }
  __asm volatile("ecall" ::: "memory");
}

// ---- the trap ---------------------------------------------------------------

//! Called from context.S with mcause and the context it just saved. Returns
//! the stack pointer to restore, or 0 to keep the one the trap came in on.
//!
//! The frame is passed in rather than recovered here: inside this function sp
//! is its own stack frame, not the saved context.
//! The newest trap's saved context, for a handler that wants to know what it
//! interrupted: the watchdog's first stage, recording where a hang is.
uint32_t *g_riscv_trap_ctx;

uint32_t pbl_riscv_trap_c(uint32_t mcause, uint32_t *ctx) {
  g_riscv_isr_depth++;
  g_riscv_trap_ctx = ctx;

  if ((mcause & MCAUSE_INTERRUPT) != 0u) {
    pbl_riscv_soc_irq(mcause & MCAUSE_CODE);
  } else if ((mcause & MCAUSE_CODE) == MCAUSE_ECALL_M) {
    // Step over the ecall, or the mret returns straight into it again.
    ctx[CTX_MEPC] += 4u;
  } else {
    pbl_riscv_soc_fault(mcause);
  }

  // From here to the mret the trap is unwinding: the depth is about to say
  // "not in a trap" while this code is still running on the interrupt stack.
  // An interrupt taken in that window would believe it was the outermost trap
  // and park an interrupt-stack pointer into the current thread. ISR code can
  // re-enable interrupts by unlocking down to zero, so close the window
  // explicitly; the mret restores the interrupted thread's own mstatus.
  arch_irq_disable();

  g_riscv_isr_depth--;

  if (g_riscv_isr_depth != 0u) {
    // Nested: the outermost trap does the switch.
    return 0u;
  }
  if (s_switch_pending == 0u) {
    return 0u;
  }
  s_switch_pending = 0u;

  struct pbl_thread *next = sched_next;
  pbl_power_stats_switch(pbl_cur, next);
  arch_cur_set(next);
  uintptr_t sp = (uintptr_t)next->backend.sp;
  // A thread's saved stack pointer must land inside the stack it was given.
  // Restoring a bad one puts the fault miles from its cause -- the first time
  // this went wrong it surfaced as an instruction fetch at address 0 with the
  // trap frame already unusable. Two compares on the switch path is a cheap
  // price for naming the offender instead.
  uintptr_t lo = (uintptr_t)next->stack;
  if (sp < lo || sp > lo + next->stack_size) {
    g_riscv_bad_sp = sp;
    g_riscv_bad_thread = next;
    PBL_ASSERTN(false);
  }
  return sp;
}

// ---- start and idle ---------------------------------------------------------

// The SoC's startup code has set up the CPU before kernel_init() runs.
void arch_early_init(void) {}

void arch_init(void) {}

void arch_start(void) {
  // The C3 forces vectored mode: bits[1:0] of mtvec are read-only 01, so
  // writing the table base is enough.
  __asm volatile("csrw mtvec, %0" ::"r"((uintptr_t)pbl_riscv_vectors));

  pbl_riscv_start_first();
}

void arch_idle(pbl_tick_t max_ticks) {
  // With MIE clear an interrupt still ends wfi, but only runs once it is set again.
  __asm volatile("csrci mstatus, 8" ::: "memory");
  pbl_riscv_soc_idle_check();
  if (sched_idle_confirm()) {
    // Read again under the mask: a thread that ran since the idle thread's
    // read may have set a nearer timeout, and sleeping to the old one loses it.
    (void)max_ticks;
    idle_enter(sched_idle_ticks());
  }
  __asm volatile("csrsi mstatus, 8" ::: "memory");
}

// ---- introspection ----------------------------------------------------------

void arch_thread_saved_regs(const struct pbl_thread *t, struct pbl_thread_saved_regs *regs) {
  const uint32_t *ctx = (const uint32_t *)t->backend.sp;
  regs->pc = ctx ? ctx[CTX_MEPC] : 0u;
  regs->lr = ctx ? ctx[CTX_RA] : 0u;
  // No privilege split here: every thread runs in machine mode.
  regs->control = 0u;
}

void arch_thread_info_regs(const struct pbl_thread *t, uint32_t regs[PBL_THREAD_REG_COUNT]) {
  const uint32_t *ctx = (const uint32_t *)t->backend.sp;
  memset(regs, 0, PBL_THREAD_REG_COUNT * sizeof(uint32_t));
  if (!ctx) {
    return;
  }
  regs[PBL_THREAD_REG_PC] = ctx[CTX_MEPC];
  regs[PBL_THREAD_REG_LR] = ctx[CTX_RA];
  regs[PBL_THREAD_REG_SP] = (uint32_t)(uintptr_t)ctx + CTX_SIZE;
}

// The SoCs select SOC_HAS_RESET; nothing generic resets a RISC-V core.
[[noreturn]] void arch_reset(void) {
  for (;;) {
    __asm volatile("wfi");
  }
}
