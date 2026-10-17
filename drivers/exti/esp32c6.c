/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C6 GPIO External Interrupt (EXTI) driver
 *
 * GPIO interrupt source 16 → CPU interrupt line 5.
 * All GPIO pins share a single interrupt source; the ISR reads
 * GPIO_STATUS_REG to determine which pin(s) fired.
 *
 * Register references: ESP32-C6 TRM §5 (IO MUX and GPIO Matrix)
 */

#include <pbl/drivers/exti.h>


/* ── GPIO registers ─────────────────────────────────────────────── */

#define GPIO_BASE               0x60091000
#define GPIO_PIN_REG(n)         (*(volatile uint32_t *)(GPIO_BASE + 0x074 + (n) * 4))
#define GPIO_IN_REG             (*(volatile uint32_t *)(GPIO_BASE + 0x03C))
#define GPIO_STATUS_REG         (*(volatile uint32_t *)(GPIO_BASE + 0x044))
#define GPIO_STATUS_W1TC_REG    (*(volatile uint32_t *)(GPIO_BASE + 0x04C))

/* IO_MUX per-pin register (controls input enable, pull-up/down, function) */
#define IO_MUX_REG(n)           (*(volatile uint32_t *)(0x60090004 + (n) * 4))
#define IO_MUX_FUN_IE           (1 << 9)   /* Input enable */
#define IO_MUX_FUN_WPU          (1 << 8)   /* Pull-up enable */
#define IO_MUX_FUN_WPD          (1 << 7)   /* Pull-down enable */
#define IO_MUX_MCU_SEL_S        12         /* MCU_SEL field at bits [14:12] (TRM §5) */
#define IO_MUX_MCU_SEL_MASK     (0x7 << IO_MUX_MCU_SEL_S)
#define IO_MUX_MCU_SEL_GPIO     (1 << IO_MUX_MCU_SEL_S)  /* Function 1 = GPIO */

/* GPIO_PINn_REG fields */
#define PIN_INT_TYPE_SHIFT      7
#define PIN_INT_TYPE_MASK       (0x7 << PIN_INT_TYPE_SHIFT)
#define PIN_INT_ENA_SHIFT       13
#define PIN_INT_ENA_CPU         (1 << PIN_INT_ENA_SHIFT)

/* Interrupt type values */
#define INT_TYPE_DISABLE        0
#define INT_TYPE_RISING         1
#define INT_TYPE_FALLING        2
#define INT_TYPE_BOTH           3
#define INT_TYPE_LOW_LEVEL      4
#define INT_TYPE_HIGH_LEVEL     5

/* ── Interrupt matrix ───────────────────────────────────────────── */

/*
 * The matrix holds only the source map here, and the GPIO source is 30 on this
 * part rather than the C3's 16 -- the peripheral sources are renumbered
 * wholesale. Enable, type, clear and priority live in PLIC_MX, in the
 * core-local window at 0x20001000; the C3's INTMTX + 0x104..0x114 offsets land
 * inside this part's source map, so writing them would rewrite other
 * peripherals' routing instead of enabling this line.
 */
#define INTMTX_BASE             0x60010000
#define GPIO_INT_SRC            30
#define GPIO_INT_MAP_REG        (*(volatile uint32_t *)(INTMTX_BASE + GPIO_INT_SRC * 4))

#define PLIC_MX_BASE            0x20001000
#define CPU_INT_ENABLE_REG      (*(volatile uint32_t *)(PLIC_MX_BASE + 0x00))
#define CPU_INT_TYPE_REG        (*(volatile uint32_t *)(PLIC_MX_BASE + 0x04))
#define CPU_INT_CLEAR_REG       (*(volatile uint32_t *)(PLIC_MX_BASE + 0x08))
#define CPU_INT_PRI_REG(n)      (*(volatile uint32_t *)(PLIC_MX_BASE + 0x10 + (n) * 4))

/*
 * mxint_clear is level-held on this part, not write-1-to-clear as the C3's
 * equivalent is: a bit left set holds that line cleared and it never becomes
 * pending again. Observed on hardware -- the I2C driver's bare assignment left
 * bit 10 standing in the register. So every clear is a pulse.
 */
#define CPU_INT_CLEAR_PULSE(line)        \
  do {                                   \
    CPU_INT_CLEAR_REG |= (1u << (line)); \
    CPU_INT_CLEAR_REG &= ~(1u << (line));\
  } while (0)

/* Line 9, not the C3's 6: line 7 is a core-local interrupt on this part so the
 * tick took 8, and GPIO and I2C shifted up with it. Must match
 * LINE_IS_RESERVED() in soc/esp32c6/intr.c and GPIO_CPU_INT_LINE in
 * soc/esp32c6/idle.c. */
#define GPIO_CPU_INT_LINE       9
#define GPIO_CPU_INT_PRIORITY   2

/* ── Callback table (one per GPIO, only allocate for the pins we use) ── */

#define GPIO_MAX_PIN            22  /* ESP32-C6 has GPIO0–21 */

static ExtiHandlerCallback s_callbacks[GPIO_MAX_PIN];
static bool s_matrix_initialized = false;

static void prv_init_interrupt_matrix(void) {
  if (s_matrix_initialized) {
    return;
  }

  /* Map GPIO peripheral interrupt source (16) → CPU line 6 */
  GPIO_INT_MAP_REG = GPIO_CPU_INT_LINE;

  /* Configure CPU interrupt line 6: level-triggered (bit=0).
   * exti_disable() clears CPU_INT_ENABLE_REG bit 9 on first dispatch, stopping
   * level-triggered re-entry until exti_enable() re-arms it. */
  CPU_INT_TYPE_REG &= ~(1u << GPIO_CPU_INT_LINE);
  CPU_INT_PRI_REG(GPIO_CPU_INT_LINE) = GPIO_CPU_INT_PRIORITY;

  /* Clear ALL stale GPIO status + CPU pending.
   * Do NOT enable CPU line 6 here — exti_enable() does that. */
  GPIO_STATUS_W1TC_REG = 0x3FFFFF;
  CPU_INT_CLEAR_PULSE(GPIO_CPU_INT_LINE);

  s_matrix_initialized = true;
}

void exti_configure_pin(ExtiConfig cfg, ExtiTrigger trigger, ExtiHandlerCallback cb) {
  uint32_t pin = cfg.gpio_pin;
  if (pin >= GPIO_MAX_PIN) {
    return;
  }

  prv_init_interrupt_matrix();

  /* Store callback */
  s_callbacks[pin] = cb;

  /* Select edge/level type */
  uint32_t int_type;
  switch (trigger) {
    case ExtiTrigger_Rising:        int_type = INT_TYPE_RISING; break;
    case ExtiTrigger_Falling:       int_type = INT_TYPE_FALLING; break;
    case ExtiTrigger_RisingFalling: int_type = INT_TYPE_BOTH; break;
    default:                        int_type = INT_TYPE_DISABLE; break;
  }

  /* Configure IO_MUX: GPIO function, input-enable, pull resistor */
  uint32_t mux = IO_MUX_REG(pin);
  mux &= ~(IO_MUX_MCU_SEL_MASK | IO_MUX_FUN_WPU | IO_MUX_FUN_WPD);
  mux |= IO_MUX_MCU_SEL_GPIO | IO_MUX_FUN_IE;
  if (cfg.pull == GPIO_PuPd_UP) {
    mux |= IO_MUX_FUN_WPU;
  } else if (cfg.pull == GPIO_PuPd_DOWN) {
    mux |= IO_MUX_FUN_WPD;
  }
  IO_MUX_REG(pin) = mux;

  /* Configure GPIO_PINn: set INT_TYPE, clear INT_ENA (disabled until exti_enable) */
  uint32_t reg = GPIO_PIN_REG(pin);
  reg &= ~(PIN_INT_TYPE_MASK | PIN_INT_ENA_CPU);
  reg |= (int_type << PIN_INT_TYPE_SHIFT);
  GPIO_PIN_REG(pin) = reg;

  /* Clear any pending status for this pin */
  GPIO_STATUS_W1TC_REG = (1u << pin);
}

void exti_enable(ExtiConfig config) {
  uint32_t pin = config.gpio_pin;
  if (pin >= GPIO_MAX_PIN) {
    return;
  }

  /* Mask MIE with a raw CSR write rather than pbl_irq_lock/unlock. Unlocking
   * down to zero takes any switch the kernel has pending, which would move
   * system_task away before this function returns. Bypassing the kernel's
   * nesting counter is safe here because exti_enable is never called with the
   * irq lock held. */
  __asm__ volatile ("csrc mstatus, 8" ::: "memory");
  GPIO_STATUS_W1TC_REG = (1u << pin);
  __asm__ volatile ("fence ow, ow" ::: "memory");
  CPU_INT_CLEAR_PULSE(GPIO_CPU_INT_LINE);
  GPIO_PIN_REG(pin) |= PIN_INT_ENA_CPU;
  CPU_INT_ENABLE_REG |= (1u << GPIO_CPU_INT_LINE);
  __asm__ volatile ("csrs mstatus, 8" ::: "memory");
}

void exti_disable(ExtiConfig config) {
  uint32_t pin = config.gpio_pin;
  if (pin >= GPIO_MAX_PIN) {
    return;
  }

  /* Clear INT_ENA AND disable the CPU line — both required.
   * With CPU_INT_ENABLE_REG still set, the level-triggered CPU line 9
   * stays asserted whenever GPIO_STATUS is non-zero, re-entering the ISR
   * continuously even with PIN_INT_ENA_CPU cleared.  exti_enable() re-arms
   * both. Also flush STATUS and CPU pending to avoid a stale re-fire on
   * the next exti_enable(). */
  GPIO_PIN_REG(pin) &= ~PIN_INT_ENA_CPU;
  CPU_INT_ENABLE_REG &= ~(1u << GPIO_CPU_INT_LINE);
  GPIO_STATUS_W1TC_REG = (1u << pin);
  CPU_INT_CLEAR_PULSE(GPIO_CPU_INT_LINE);
}

/* ── ISR — called from portASM.S prv_gpio_isr trampoline ───────── */

int isr_count = 0;
int dispatch_count = 0;
int isr_nonzero_status = 0;

void esp32c6_gpio_isr(void) {
  isr_count++;
  uint32_t status = GPIO_STATUS_REG;
  if (status) { isr_nonzero_status++; }

  /* Mask INT_ENA on all firing pins before dispatching.  For a level-triggered
   * CPU line the peripheral output stays asserted until the source is gated;
   * clearing PIN_INT_ENA_CPU stops re-entry at the source while leaving
   * CPU_INT_ENABLE_REG untouched, so exti_enable() can never be clobbered. */
  { uint32_t bits = status;
    while (bits) {
      uint32_t pin = __builtin_ctz(bits);
      bits &= ~(1u << pin);
      if (pin < GPIO_MAX_PIN) {
        GPIO_PIN_REG(pin) &= ~PIN_INT_ENA_CPU;
      }
    }
  }
  __asm__ volatile ("fence ow, ow" ::: "memory");

  GPIO_STATUS_W1TC_REG = status;
  CPU_INT_CLEAR_PULSE(GPIO_CPU_INT_LINE);
  bool did_dispatch = false;
  while (status) {
    uint32_t pin = __builtin_ctz(status);
    status &= ~(1u << pin);
    if (pin < GPIO_MAX_PIN && s_callbacks[pin]) {
      s_callbacks[pin]();
      did_dispatch = true;
    }
  }
  if (did_dispatch) {
    dispatch_count++;
  }

  // Nothing to do: whatever this ISR woke has already asked the scheduler
  // for a switch, and the trap exit performs it.
}
