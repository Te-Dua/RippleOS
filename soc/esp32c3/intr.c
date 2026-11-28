/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Runtime interrupt allocation for the ESP32-C3 interrupt matrix.
 *
 * The matrix maps ~62 peripheral sources onto 31 CPU interrupt lines. Drivers
 * in this tree pick their line at compile time and get a dedicated trampoline
 * in portASM.S; the BLE controller instead asks for one at runtime, so lines
 * without a compile-time owner route to a shared trampoline that calls
 * esp32c3_intr_dispatch() with the line number.
 */

#include "pbl/kernel/irq.h"
#include "esp32c3_intr.h"

#include <stddef.h>

#include "pbl/mcu/interrupts.h"
#include <pbl/logging/logging.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>

#define INTMTX_BASE 0x600C2000

#define REG32(addr) (*(volatile uint32_t *)(addr))

#define INTMTX_SRC_MAP(src)  REG32(INTMTX_BASE + (src) * 4)
#define CPU_INT_ENABLE_REG   REG32(INTMTX_BASE + 0x104)
#define CPU_INT_TYPE_REG     REG32(INTMTX_BASE + 0x108)
#define CPU_INT_CLEAR_REG    REG32(INTMTX_BASE + 0x10C)
#define CPU_INT_PRI_REG(n)   REG32(INTMTX_BASE + 0x114 + (n) * 4)
#define CPU_INT_THRESH_REG   REG32(INTMTX_BASE + 0x194)
#define CPU_INT_EIP_STATUS   REG32(INTMTX_BASE + 0x110)

#define NUM_CPU_LINES 32

/*
 * Lines already spoken for: 6 GPIO, 7 SYSTIMER tick, 8 I2C_EXT0 (each with its
 * own trampoline), and 5, which the ROM/SDK uses for UART0. Everything else in
 * 1..31 is available. Line 0 does not exist as an interrupt.
 */
#define LINE_IS_RESERVED(n) ((n) == 5 || (n) == 6 || (n) == 7 || (n) == 8)

typedef struct {
  esp32c3_intr_handler_t handler;
  void *arg;
  int source;
} IntrSlot;

static IntrSlot s_slots[NUM_CPU_LINES];
volatile uint32_t g_intr_dispatches;

/*
 * The matrix compares each line's priority against CPU_INT_THRESH_REG. The
 * register's documented range is 1..15 and IDF always runs with a threshold of
 * 1, so give every line a nonzero default priority and raise the threshold in
 * the same breath -- a line left at priority 0 would be masked out the moment
 * the threshold stops being 0.
 */
void esp32c3_intr_init(void) {
  for (int line = 1; line < NUM_CPU_LINES; line++) {
    CPU_INT_PRI_REG(line) = 1;
  }
  CPU_INT_THRESH_REG = 1;
}

/* Called from prv_generic_isr in portASM.S with the CPU line number. */
void esp32c3_intr_dispatch(uint32_t line) {
  if (line >= NUM_CPU_LINES) {
    return;
  }

  g_intr_dispatches++;
  IntrSlot *slot = &s_slots[line];
  if (slot->handler == NULL) {
    /* Nothing registered. Mask it rather than spin forever in a level-
     * triggered storm; the source is misconfigured either way. */
    CPU_INT_ENABLE_REG &= ~(1u << line);
    return;
  }

  /*
   * Raise the matrix threshold to this line's priority for the duration of the
   * handler, and put it back afterwards.
   *
   * Interrupts do not nest here -- every handler runs with MIE clear -- so this
   * is not about masking. It is about being honest to code that asks what
   * context it is in. esp-hal derives its run level from this register
   * (current_runlevel() reads CPU_INT_THRESH_REG and subtracts one), and
   * esp-radio's OSI is_in_isr() hook is `!RunLevel::current().is_thread()`.
   * Leaving the threshold at its idle value meant is_in_isr() answered "no"
   * while the BLE controller was inside its own interrupt handler, so the
   * controller took its task-context path from an ISR and corrupted the
   * link-layer scheduler's state. That surfaced as a connection attempt
   * crashing in r_sch_arb_event_start_isr_hack on a garbage event callback.
   */
  uint32_t prev_thresh = CPU_INT_THRESH_REG;
  CPU_INT_THRESH_REG = CPU_INT_PRI_REG(line) + 1;

  slot->handler(slot->arg);

  CPU_INT_THRESH_REG = prev_thresh;
}

int esp32c3_intr_alloc(int source, int priority, bool edge_triggered,
                       esp32c3_intr_handler_t handler, void *arg, int *line_out) {
  PBL_ASSERTN(handler != NULL);

  if (source < 0 || source >= 64 || priority < 1 || priority > 15) {
    return -1;
  }

  int line = -1;
  /* Allocate low-numbered lines first, as IDF does. */
  pbl_irq_lock();
  for (int i = 1; i < NUM_CPU_LINES; i++) {
    if (!LINE_IS_RESERVED(i) && s_slots[i].handler == NULL) {
      line = i;
      s_slots[i].handler = handler;
      s_slots[i].arg = arg;
      s_slots[i].source = source;
      break;
    }
  }
  pbl_irq_unlock();

  if (line < 0) {
    PBL_LOG_ERR("no free CPU interrupt line for source %d", source);
    return -1;
  }

  INTMTX_SRC_MAP(source) = (uint32_t)line;

  if (edge_triggered) {
    CPU_INT_TYPE_REG |= (1u << line);
  } else {
    CPU_INT_TYPE_REG &= ~(1u << line);
  }

  CPU_INT_PRI_REG(line) = (uint32_t)priority;
  CPU_INT_CLEAR_REG = (1u << line);
  CPU_INT_ENABLE_REG |= (1u << line);

  PBL_LOG_DBG("intr: source %d -> line %d (prio %d, %s)", source, line, priority,
              edge_triggered ? "edge" : "level");

  if (line_out != NULL) {
    *line_out = line;
  }
  return 0;
}

int esp32c3_intr_attach(int line, esp32c3_intr_handler_t handler, void *arg) {
  if (line <= 0 || line >= NUM_CPU_LINES || handler == NULL) {
    return -1;
  }

  pbl_irq_lock();
  s_slots[line].handler = handler;
  s_slots[line].arg = arg;
  pbl_irq_unlock();
  return 0;
}

void esp32c3_intr_free(int line) {
  if (line <= 0 || line >= NUM_CPU_LINES) {
    return;
  }

  CPU_INT_ENABLE_REG &= ~(1u << line);
  /* Point the source back at line 0, i.e. nowhere. */
  if (s_slots[line].handler != NULL) {
    INTMTX_SRC_MAP(s_slots[line].source) = 0;
  }

  pbl_irq_lock();
  s_slots[line] = (IntrSlot){0};
  pbl_irq_unlock();
}

void esp32c3_intr_enable(int line) {
  if (line > 0 && line < NUM_CPU_LINES) {
    CPU_INT_ENABLE_REG |= (1u << line);
  }
}

void esp32c3_intr_disable(int line) {
  if (line > 0 && line < NUM_CPU_LINES) {
    CPU_INT_ENABLE_REG &= ~(1u << line);
  }
}

void esp32c3_intr_dump(int line) {
  uint32_t mstatus;
  __asm__ volatile("csrr %0, mstatus" : "=r"(mstatus));
  PBL_LOG_INFO("intr[%d]: src %d en=%d type=%d pri=%u", line, s_slots[line].source,
               (int)((CPU_INT_ENABLE_REG >> line) & 1), (int)((CPU_INT_TYPE_REG >> line) & 1),
               (unsigned)CPU_INT_PRI_REG(line));
  PBL_LOG_INFO("intr[%d]: thresh=%u mstatus=%x disp=%u", line, (unsigned)CPU_INT_THRESH_REG,
               (unsigned)mstatus, (unsigned)g_intr_dispatches);
}

/* OR of everything seen pending in the matrix over a tight sampling loop. */
uint32_t esp32c3_intr_sample_pending(uint32_t iterations) {
  uint32_t seen = 0;
  for (uint32_t i = 0; i < iterations; i++) {
    seen |= CPU_INT_EIP_STATUS;
  }
  return seen;
}
