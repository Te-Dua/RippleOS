/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The seams kernel/arch/riscv leaves for the SoC: routing an interrupt line,
//! starting the tick, and idling.

#include <stdbool.h>
#include <stdint.h>

#include "esp32c6_sleep.h"
#include "kernel/util/idle.h"
#include "pbl/drivers/mcu_reboot_reason.h"
#include "pbl/kernel/idle.h"
#include <pbl/util/size.h>

void esp32c6_intr_dispatch(uint32_t line);
void esp32c6_systimer_isr(void);
uint64_t esp32c6_systimer_now(void);
uint64_t esp32c6_systimer_event_in_us(void);
void esp32c6_gpio_isr(void);
void esp32c6_i2c_isr(void);

//! Lines with a fixed owner on this board. The rest are handed out at runtime
//! -- the BLE controller's, mostly -- and go through the interrupt matrix's
//! own table.
//!
//! GPIO and I2C are here rather than registered because they have no
//! allocation step to register in: the sources are wired to these lines by
//! the board, and the drivers only ever provided a handler.
//! Shifted up from the C3's 6/7/8. Lines 3, 4, 7 and 8 do not deliver on this
//! part -- measured, see intr.c -- so GPIO takes 9, I2C 10 and the tick 11.
//! These have to match LINE_IS_RESERVED() in intr.c, GPIO_CPU_INT_LINE in
//! drivers/exti/esp32c6.c, the board's I2CBusHal, and
//! SYSTIMER_CPU_INT_LINE in startup.
#define GPIO_CPU_INT_LINE 9u
#define I2C_CPU_INT_LINE 10u
#define TICK_CPU_INT_LINE 11u

void pbl_riscv_soc_irq(uint32_t line) {
  switch (line) {
    case TICK_CPU_INT_LINE:
      esp32c6_systimer_isr();
      return;
    case GPIO_CPU_INT_LINE:
      esp32c6_gpio_isr();
      return;
    case I2C_CPU_INT_LINE:
      esp32c6_i2c_isr();
      return;
    default:
      esp32c6_intr_dispatch(line);
      return;
  }
}

#ifdef CONFIG_ESP32C6_LIGHT_SLEEP
uint32_t pebble_light_sleep(uint64_t max_us, bool bt);
bool esp32c6_light_sleep_allowed(bool *bt);

//! Shortest gap worth a light sleep: entry and exit cost about 1 ms.
#define LIGHT_SLEEP_MIN_TICKS 5u

#define GPIO_PIN_REG(n) (*(volatile uint32_t *)(0x60091074u + (n) * 4u))
#define GPIO_PIN_INT_TYPE_MASK (0x7u << 7)
#define GPIO_PIN_INT_TYPE_RISING (1u << 7)
#define GPIO_PIN_INT_TYPE_LOW_LEVEL (4u << 7)
#define GPIO_PIN_INT_TYPE_HIGH_LEVEL (5u << 7)
#define GPIO_PIN_WAKEUP_ENABLE (1u << 10)
#define GPIO_PIN_INT_ENA_MASK (0x1Fu << 13)
#define PMU_SLP_WAKEUP_CNTL2 (*(volatile uint32_t *)(0x600B0000u + 0x128u))
#define PMU_WAKEUP_GPIO (1u << 2)
#define PMU_WAKEUP_BT (1u << 10)

//! The pins that end a light sleep: touch INT and BOOT, active low, and PWR,
//! active high.
static const uint8_t s_wake_pins[] = {15, 9, 18};
static uint32_t s_wake_pin_saved[sizeof(s_wake_pins)];

//! Diagnostics, read over JTAG.
volatile uint32_t g_esp32c6_light_sleeps;
volatile uint32_t g_esp32c6_light_sleep_rejects;
//! SYSTIMER counts (16 MHz) spent in light sleep, to compare against uptime.
volatile uint64_t g_esp32c6_light_sleep_time;
//! The light sleeps taken with the BLE controller asleep, and those of them
//! its sleep timer ended.
volatile uint32_t g_esp32c6_light_sleeps_bt;
volatile uint32_t g_esp32c6_light_sleep_bt_wakes;

//! The GPIO wake path is level-triggered, so a pin that listens on an edge
//! listens on the level that edge leads to for the sleep. Pins whose
//! interrupt is masked stay out of it.
static void prv_wake_pins_arm(void) {
  for (unsigned i = 0; i < sizeof(s_wake_pins); i++) {
    const uint32_t reg = GPIO_PIN_REG(s_wake_pins[i]);
    s_wake_pin_saved[i] = reg;
    if (reg & GPIO_PIN_INT_ENA_MASK) {
      const uint32_t level = (reg & GPIO_PIN_INT_TYPE_MASK) == GPIO_PIN_INT_TYPE_RISING
                                 ? GPIO_PIN_INT_TYPE_HIGH_LEVEL
                                 : GPIO_PIN_INT_TYPE_LOW_LEVEL;
      GPIO_PIN_REG(s_wake_pins[i]) =
          (reg & ~GPIO_PIN_INT_TYPE_MASK) | level | GPIO_PIN_WAKEUP_ENABLE;
    }
  }
  PMU_SLP_WAKEUP_CNTL2 |= PMU_WAKEUP_GPIO;
}

static void prv_wake_pins_disarm(void) {
  PMU_SLP_WAKEUP_CNTL2 &= ~PMU_WAKEUP_GPIO;
  for (unsigned i = 0; i < sizeof(s_wake_pins); i++) {
    GPIO_PIN_REG(s_wake_pins[i]) = s_wake_pin_saved[i];
  }
}
#endif

static volatile uint32_t s_sleep_inhibit;

void esp32c6_sleep_inhibit(Esp32c6SleepInhibit source, bool inhibit) {
  uint32_t mstatus;
  __asm volatile("csrrci %0, mstatus, 8" : "=r"(mstatus)::"memory");
  if (inhibit) {
    s_sleep_inhibit |= source;
  } else {
    s_sleep_inhibit &= ~(uint32_t)source;
  }
  __asm volatile("csrs mstatus, %0" ::"r"(mstatus & 8u) : "memory");
}

enum {
  IDLE_WFI,
#ifdef CONFIG_ESP32C6_LIGHT_SLEEP
  IDLE_LIGHT_SLEEP,
#endif
};

static void prv_wfi(void) {
  __asm volatile("wfi");
}

#ifdef CONFIG_ESP32C6_LIGHT_SLEEP
//! Whether the light sleep the limit allowed can keep the BLE controller asleep.
static bool s_sleep_bt;

static void prv_light_sleep(void) {
  // The PLL stops and the SYSTIMER with it; esp-hal moves the counter on by
  // the time slept, so the kernel catches up from it as usual.
  const uint64_t max_us = esp32c6_systimer_event_in_us();
  if (max_us < 1000u) {
    prv_wfi();
    return;
  }
  prv_wake_pins_arm();
  const uint64_t before = esp32c6_systimer_now();
  const uint32_t cause = pebble_light_sleep(max_us, s_sleep_bt);
  if (cause != 0) {
    g_esp32c6_light_sleep_time += esp32c6_systimer_now() - before;
    g_esp32c6_light_sleeps++;
    if (s_sleep_bt) {
      g_esp32c6_light_sleeps_bt++;
      if (cause & PMU_WAKEUP_BT) {
        g_esp32c6_light_sleep_bt_wakes++;
      }
    }
  } else {
    g_esp32c6_light_sleep_rejects++;
  }
  prv_wake_pins_disarm();
}
#endif

const struct pbl_idle_state pbl_soc_idle_states[] = {
  [IDLE_WFI] = {.name = "wfi", .min_ticks = 1, .exit_ticks = 0, .enter = prv_wfi},
#ifdef CONFIG_ESP32C6_LIGHT_SLEEP
  // Entry and exit cost about 1 ms.
  [IDLE_LIGHT_SLEEP] = {.name = "light",
                        .min_ticks = LIGHT_SLEEP_MIN_TICKS,
                        .exit_ticks = 1,
                        .enter = prv_light_sleep},
#endif
};
const size_t pbl_soc_num_idle_states = ARRAY_LENGTH(pbl_soc_idle_states);

int pbl_soc_idle_state_limit(void) {
  if (!idle_is_allowed()) {
    return -1;
  }
#ifdef CONFIG_ESP32C6_LIGHT_SLEEP
  bool bt = false;
  if (s_sleep_inhibit == 0 && esp32c6_light_sleep_allowed(&bt)) {
    s_sleep_bt = bt;
    return IDLE_LIGHT_SLEEP;
  }
#endif
  return IDLE_WFI;
}

// ---- stubs this SoC has no hardware for ------------------------------------

void dump_current_runtime_stats(void) {}
void mcu_fpu_cleanup(void) {}

McuRebootReason watchdog_clear_reset_flag(void) { return (McuRebootReason){0}; }

