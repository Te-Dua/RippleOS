/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Interrupt allocation for the ESP32-C6.
 *
 * The C3 (soc/esp32c3/intr.c) has one block at 0x600C2000 that both routes a
 * peripheral source to a CPU line and carries that line's enable, type,
 * priority and threshold. This part splits the job in two:
 *
 *   - INTERRUPT_CORE0 (ESP32C6_INTMTX_BASE) holds the source map, one 32-bit
 *     register per peripheral source at base + src * 4, same shape as the C3's.
 *     It also has its own CLOCK_GATE at +0x140, and the whole block needs
 *     ungating through PCR_INTMTX_CONF -- which startup does. The C3's matrix
 *     sits in the always-on SYSTEM block and needs neither.
 *
 *   - PLIC_MX (ESP32C6_PLIC_MX_BASE, 0x20001000) owns enable, type, clear,
 *     per-line priority, threshold and claim. Note the address: it is in the
 *     0x2000_0000 core-local window, not the 0x6000_0000 peripheral window.
 *
 * Usable external line IDs are 1-2, 5-6 and 9-31. That set is measured, not
 * assumed: pointing a continuously-asserting source at each line in turn and
 * watching the PLIC's emip_status shows 3, 4, 7 and 8 never deliver, while
 * every other line does. An earlier revision of this file claimed 8-31 on the
 * strength of a summary, put the kernel tick on line 8, and the watch booted
 * into an idle loop that never ticked -- the matrix asserted, the PLIC had the
 * line enabled, and nothing ever became pending. Note that line 8 is *writable*
 * in mxint_enable, so the register reads back as though it were armed.
 *
 * Offsets below were read off the esp32c6 PAC's plic_mx and interrupt_core0
 * register blocks.
 */

#include "esp32c6_intr.h"
#include "esp32c6_regs.h"

#include "pbl/kernel/irq.h"

#include <stddef.h>

#include "pbl/mcu/interrupts.h"
#include <pbl/logging/logging.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>

/* INTERRUPT_CORE0: source map, one word per source. */
#define INTMTX_SRC_MAP(src) ESP32C6_REG32(ESP32C6_INTMTX_BASE + (src) * 4)
#define INTMTX_CLOCK_GATE   ESP32C6_REG32(ESP32C6_INTMTX_BASE + 0x140)

/* PLIC_MX */
#define PLIC_MX_INT_ENABLE  ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x00)
#define PLIC_MX_INT_TYPE    ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x04)
#define PLIC_MX_INT_CLEAR   ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x08)
#define PLIC_MX_EMIP_STATUS ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x0C)
#define PLIC_MX_INT_PRI(n)  ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x10 + (n) * 4)
#define PLIC_MX_INT_THRESH  ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x90)
#define PLIC_MX_INT_CLAIM   ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x94)

#define NUM_CPU_LINES 32

/* Measured on hardware: 3, 4, 7 and 8 never deliver. */
#define LINE_IS_EXTERNAL(n) \
  (((n) >= 1 && (n) <= 2) || ((n) >= 5 && (n) <= 6) || ((n) >= 9 && (n) <= 31))

/*
 * Lines with a compile-time owner, matching the trampolines idle.c dispatches
 * on. The C3 claims 6 for GPIO, 7 for the tick and 8 for I2C, with 5 held by
 * the ROM for UART0. Neither 7 nor 8 delivers here, so GPIO takes 9, I2C 10
 * and the tick 11.
 */
#define LINE_IS_RESERVED(n) \
  (!LINE_IS_EXTERNAL(n) || (n) == 5 || (n) == 9 || (n) == 10 || (n) == 11)

typedef struct {
  esp32c6_intr_handler_t handler;
  void *arg;
  int source;
} IntrSlot;

static IntrSlot s_slots[NUM_CPU_LINES];
volatile uint32_t g_intr_dispatches;

/*
 * Each line's priority is compared against PLIC_MX_INT_THRESH. Give every
 * usable line a nonzero priority first, then raise the threshold -- in that
 * order. Reversing it masks every line still sitting at 0, which is what the
 * C3 was bitten by.
 */
void esp32c6_intr_init(void) {
  /* The matrix has a local gate on top of the PCR one. Both have to be on or
   * every source-map write reads back as zero. */
  INTMTX_CLOCK_GATE = 1;

  for (int line = 1; line < NUM_CPU_LINES; line++) {
    if (LINE_IS_EXTERNAL(line)) {
      PLIC_MX_INT_PRI(line) = 1;
    }
  }

  /*
   * Zero, not the C3's 1. The C3 compares a line's priority against the
   * threshold inclusively, so priority 1 passes a threshold of 1; that is not
   * worth relying on here, and with every priority at 1 a threshold of 0 lets
   * them all through under either rule.
   */
  PLIC_MX_INT_THRESH = 0;

  /*
   * And the part the C3 never needs: enable the lines in the core's own mie.
   *
   * On the C3 the interrupt matrix is the only gate -- nothing in this tree
   * writes mie at all, and interrupts work. The C6's PLIC instead raises the
   * line number as a bit in mip, so a line whose mie bit is clear is pending
   * in the PLIC and invisible to the core. That is exactly how the first
   * flashed build failed: emip_status showed the tick pending on its line
   * while mip stayed zero and the idle loop's wfi returned immediately
   * forever.
   *
   * All ones, as esp-radio's own PLIC path does (csrw mie, u32::MAX). Bits 3,
   * 7 and 11 are the standard software, timer and external interrupts, which
   * nothing here routes, so enabling them costs nothing.
   */
  __asm volatile("csrw mie, %0" :: "r"(0xFFFFFFFFu));
}

static int prv_find_free_line(void) {
  for (int line = 1; line < NUM_CPU_LINES; line++) {
    if (LINE_IS_RESERVED(line)) {
      continue;
    }
    if (s_slots[line].handler == NULL && s_slots[line].source == 0) {
      return line;
    }
  }
  return -1;
}

int esp32c6_intr_alloc(int source, int priority, bool edge_triggered,
                       esp32c6_intr_handler_t handler, void *arg, int *line_out) {
  const int line = prv_find_free_line();
  if (line < 0) {
    PBL_LOG_ERR("no free CPU interrupt line for source %d", source);
    return -1;
  }

  s_slots[line].handler = handler;
  s_slots[line].arg = arg;
  s_slots[line].source = source;

  INTMTX_SRC_MAP(source) = (uint32_t)line;

  if (priority < 1) {
    priority = 1;
  } else if (priority > 15) {
    priority = 15;
  }
  PLIC_MX_INT_PRI(line) = (uint32_t)priority;

  if (edge_triggered) {
    PLIC_MX_INT_TYPE |= (1u << line);
  } else {
    PLIC_MX_INT_TYPE &= ~(1u << line);
  }

  PLIC_MX_INT_CLEAR |= (1u << line);
  PLIC_MX_INT_CLEAR &= ~(1u << line);
  PLIC_MX_INT_ENABLE |= (1u << line);

  if (line_out != NULL) {
    *line_out = line;
  }
  return 0;
}

int esp32c6_intr_attach(int line, esp32c6_intr_handler_t handler, void *arg) {
  if (line <= 0 || line >= NUM_CPU_LINES || !LINE_IS_EXTERNAL(line)) {
    return -1;
  }
  s_slots[line].handler = handler;
  s_slots[line].arg = arg;
  return 0;
}

void esp32c6_intr_free(int line) {
  if (line <= 0 || line >= NUM_CPU_LINES) {
    return;
  }
  PLIC_MX_INT_ENABLE &= ~(1u << line);
  if (s_slots[line].source != 0) {
    INTMTX_SRC_MAP(s_slots[line].source) = 0;
  }
  s_slots[line] = (IntrSlot){0};
}

void esp32c6_intr_enable(int line) {
  if (line > 0 && line < NUM_CPU_LINES) {
    PLIC_MX_INT_ENABLE |= (1u << line);
  }
}

void esp32c6_intr_disable(int line) {
  if (line > 0 && line < NUM_CPU_LINES) {
    PLIC_MX_INT_ENABLE &= ~(1u << line);
  }
}

void esp32c6_intr_dump(int line) {
  if (line <= 0 || line >= NUM_CPU_LINES) {
    return;
  }
  PBL_LOG_DBG("line %d: src=%d en=%d type=%d pri=%d thresh=%d pending=%d",
              line, s_slots[line].source,
              (int)((PLIC_MX_INT_ENABLE >> line) & 1u),
              (int)((PLIC_MX_INT_TYPE >> line) & 1u),
              (int)PLIC_MX_INT_PRI(line), (int)PLIC_MX_INT_THRESH,
              (int)((PLIC_MX_EMIP_STATUS >> line) & 1u));
}

uint32_t esp32c6_intr_sample_pending(uint32_t iterations) {
  uint32_t seen = 0;
  for (uint32_t i = 0; i < iterations; i++) {
    seen |= PLIC_MX_EMIP_STATUS;
  }
  return seen;
}

/* Called from the shared trampoline in kernel/arch/riscv with the line. */
void esp32c6_intr_dispatch(uint32_t line) {
  if (line >= NUM_CPU_LINES) {
    return;
  }
  g_intr_dispatches++;
  IntrSlot *slot = &s_slots[line];
  if (slot->handler != NULL) {
    slot->handler(slot->arg);
  }
}
