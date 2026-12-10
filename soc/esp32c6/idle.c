/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The seams kernel/arch/riscv leaves for the SoC: routing an interrupt line,
//! starting the tick, and idling.

#include <stdbool.h>
#include <stdint.h>

#include "esp32c6_sleep.h"
#include "pbl/drivers/mcu_reboot_reason.h"
#include "pbl/kernel/idle.h"
#include <pbl/drivers/watchdog/esp32c6.h>
#include <pbl/util/size.h>

#ifdef CONFIG_KERNEL_POWER_STATS
#include <inttypes.h>
#include <string.h>

#include <pbl/kernel/power_stats.h>
#include <pbl/shell/shell.h>
#endif

void esp32c6_intr_dispatch(uint32_t line);
void esp32c6_systimer_isr(void);
uint64_t esp32c6_systimer_now(void);
uint64_t esp32c6_systimer_event_in_us(void);
void esp32c6_systimer_resume(void);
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

//! An alarm long overdue has been lost, and the kernel would wait on it for
//! good. Once restarted it fires as soon as idle unmasks.
void pbl_riscv_soc_idle_check(void) {
  (void)esp32c6_systimer_rescue();
}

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

//! Shortest gap worth a light sleep: entry and exit cost about 1 ms.
#define LIGHT_SLEEP_MIN_TICKS 5u

#define GPIO_PIN_REG(n) (*(volatile uint32_t *)(0x60091074u + (n) * 4u))
#define GPIO_PIN_INT_TYPE_MASK (0x7u << 7)
#define GPIO_PIN_INT_TYPE_RISING (1u << 7)
#define GPIO_PIN_INT_TYPE_BOTH (3u << 7)
#define GPIO_PIN_INT_TYPE_LOW_LEVEL (4u << 7)
#define GPIO_PIN_INT_TYPE_HIGH_LEVEL (5u << 7)
#define GPIO_PIN_WAKEUP_ENABLE (1u << 10)
#define GPIO_PIN_INT_ENA_MASK (0x1Fu << 13)
#define GPIO_IN_REG (*(volatile uint32_t *)0x6009103Cu)
#define PMU_SLP_WAKEUP_CNTL2 (*(volatile uint32_t *)(0x600B0000u + 0x128u))
#define PMU_WAKEUP_GPIO (1u << 2)
#define PMU_WAKEUP_BT (1u << 10)

//! The pins that end a light sleep: touch INT and BOOT, active low, PWR,
//! active high, and the IMU's INT1, which toggles.
static const uint8_t s_wake_pins[] = {15, 9, 18, 16};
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
//! listens on the level that edge leads to for the sleep, and one that
//! listens on both on the level it is not at. Pins whose interrupt is masked
//! stay out of it.
static void prv_wake_pins_arm(void) {
  for (unsigned i = 0; i < sizeof(s_wake_pins); i++) {
    const uint32_t reg = GPIO_PIN_REG(s_wake_pins[i]);
    s_wake_pin_saved[i] = reg;
    if (reg & GPIO_PIN_INT_ENA_MASK) {
      const uint32_t type = reg & GPIO_PIN_INT_TYPE_MASK;
      const bool high = type == GPIO_PIN_INT_TYPE_BOTH
                            ? (GPIO_IN_REG & (1u << s_wake_pins[i])) == 0u
                            : type == GPIO_PIN_INT_TYPE_RISING;
      const uint32_t level = high ? GPIO_PIN_INT_TYPE_HIGH_LEVEL : GPIO_PIN_INT_TYPE_LOW_LEVEL;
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

#ifdef CONFIG_KERNEL_POWER_STATS
//! Why an idle that wanted light sleep took wfi instead.
enum {
  WFI_SHORT_GAP,
  WFI_INHIBIT_DISPLAY,
  WFI_INHIBIT_I2C,
  WFI_INHIBIT_AUDIO,
  WFI_BOOT_GRACE,
  WFI_USB,
  WFI_BT_AWAKE,
  WFI_NEXT_EVENT_SOON,
  WFI_REASONS,
};

static const char *const s_wfi_reason_names[WFI_REASONS] = {
  [WFI_SHORT_GAP] = "gap < 5 ticks", [WFI_INHIBIT_DISPLAY] = "display busy",
  [WFI_INHIBIT_I2C] = "i2c busy",    [WFI_INHIBIT_AUDIO] = "audio",
  [WFI_BOOT_GRACE] = "boot grace",   [WFI_USB] = "usb",
  [WFI_BT_AWAKE] = "bt awake",       [WFI_NEXT_EVENT_SOON] = "event < 1 ms",
};

//! The 16 low bits of PMU wakeup causes; bit 2 GPIO, 4 LP timer, 10 BT.
#define WAKE_CAUSE_BITS 16u

struct prv_power_stats {
  uint32_t wfi_count[WFI_REASONS];
  uint64_t wfi_time[WFI_REASONS];
  uint32_t light_sleeps;
  uint32_t light_rejects;
  uint64_t light_time;
  uint32_t wake_cause[WAKE_CAUSE_BITS];
  uint32_t screen_ons;
  uint64_t screen_on_time;
  uint64_t screen_on_since;
  bool screen_on;
};

// The panel is on from boot.
static struct prv_power_stats s_stats = {.screen_on = true};

static void prv_wfi_for(unsigned reason);
#endif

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
//! Whether this light sleep can keep the BLE controller asleep.
static bool s_sleep_bt;

static void prv_light_sleep(void) {
  // What allows light sleep changes at run time (boot grace, USB, audio, the
  // radio), so it is checked here, falling back to wfi.
  bool bt = false;
  const uint32_t inhibit = s_sleep_inhibit;
  if (inhibit != 0) {
#ifdef CONFIG_KERNEL_POWER_STATS
    prv_wfi_for(inhibit & Esp32c6SleepInhibitDisplay ? WFI_INHIBIT_DISPLAY
                : inhibit & Esp32c6SleepInhibitI2c   ? WFI_INHIBIT_I2C
                                                     : WFI_INHIBIT_AUDIO);
#else
    prv_wfi();
#endif
    return;
  }
  const Esp32c6SleepBlock block = esp32c6_light_sleep_blocker(&bt);
  if (block != Esp32c6SleepAllowed) {
#ifdef CONFIG_KERNEL_POWER_STATS
    prv_wfi_for(block == Esp32c6SleepBlockedBootGrace ? WFI_BOOT_GRACE
                : block == Esp32c6SleepBlockedUsb     ? WFI_USB
                                                      : WFI_BT_AWAKE);
#else
    prv_wfi();
#endif
    return;
  }
  s_sleep_bt = bt;

  // The PLL stops and the SYSTIMER with it; esp-hal moves the counter on by
  // the time slept, so the kernel catches up from it as usual.
  const uint64_t max_us = esp32c6_systimer_event_in_us();
  if (max_us < 1000u) {
#ifdef CONFIG_KERNEL_POWER_STATS
    prv_wfi_for(WFI_NEXT_EVENT_SOON);
#else
    prv_wfi();
#endif
    return;
  }
  prv_wake_pins_arm();
  const uint64_t before = esp32c6_systimer_now();
  const uint32_t cause = pebble_light_sleep(max_us, s_sleep_bt);
  esp32c6_systimer_resume();
  if (cause != 0) {
    g_esp32c6_light_sleep_time += esp32c6_systimer_now() - before;
    g_esp32c6_light_sleeps++;
#ifdef CONFIG_KERNEL_POWER_STATS
    s_stats.light_sleeps++;
    s_stats.light_time += esp32c6_systimer_now() - before;
    for (unsigned i = 0; i < WAKE_CAUSE_BITS; i++) {
      if (cause & (1u << i)) {
        s_stats.wake_cause[i]++;
      }
    }
#endif
    if (s_sleep_bt) {
      g_esp32c6_light_sleeps_bt++;
      if (cause & PMU_WAKEUP_BT) {
        g_esp32c6_light_sleep_bt_wakes++;
      }
    }
  } else {
    g_esp32c6_light_sleep_rejects++;
#ifdef CONFIG_KERNEL_POWER_STATS
    s_stats.light_rejects++;
#endif
  }
  prv_wake_pins_disarm();
}
#endif

#ifdef CONFIG_KERNEL_POWER_STATS
static void prv_wfi_for(unsigned reason) {
  const uint64_t before = esp32c6_systimer_now();
  prv_wfi();
  s_stats.wfi_count[reason]++;
  s_stats.wfi_time[reason] += esp32c6_systimer_now() - before;
}

//! The kernel chose wfi: the gap was too short for light sleep.
static void prv_idle_wfi(void) {
  prv_wfi_for(WFI_SHORT_GAP);
}
#else
#define prv_idle_wfi prv_wfi
#endif

const struct pbl_idle_state pbl_soc_idle_states[] = {
  [IDLE_WFI] = {.name = "wfi", .min_ticks = 1, .exit_ticks = 0, .enter = prv_idle_wfi},
#ifdef CONFIG_ESP32C6_LIGHT_SLEEP
  // Entry and exit cost about 1 ms.
  [IDLE_LIGHT_SLEEP] = {
    .name = "light", .min_ticks = LIGHT_SLEEP_MIN_TICKS, .exit_ticks = 1, .enter = prv_light_sleep
  },
#endif
};
const size_t pbl_soc_num_idle_states = PBL_ARRAY_SIZE(pbl_soc_idle_states);

#ifdef CONFIG_KERNEL_POWER_STATS
void esp32c6_power_stats_screen(bool on) {
  const uint64_t now = esp32c6_systimer_now();
  if (on && !s_stats.screen_on) {
    s_stats.screen_ons++;
    s_stats.screen_on_since = now;
  } else if (!on && s_stats.screen_on) {
    s_stats.screen_on_time += now - s_stats.screen_on_since;
  }
  s_stats.screen_on = on;
}

#define SYSTIMER_PER_MS 16000u

static uint32_t prv_ms(uint64_t systimer) {
  return (uint32_t)(systimer / SYSTIMER_PER_MS);
}

static uint32_t prv_pct100(uint64_t ms, uint64_t elapsed_ms) {
  return elapsed_ms != 0U ? (uint32_t)(ms * 10000U / elapsed_ms) : 0U;
}

static uint32_t prv_per_hour(uint64_t count, uint64_t elapsed_ms) {
  return elapsed_ms != 0U ? (uint32_t)(count * 3600000U / elapsed_ms) : 0U;
}

void pbl_soc_power_stats_print(const struct pbl_shell *sh, uint64_t elapsed_ms) {
  struct prv_power_stats st;
  uint32_t mstatus;
  __asm volatile("csrrci %0, mstatus, 8" : "=r"(mstatus)::"memory");
  st = s_stats;
  __asm volatile("csrs mstatus, %0" ::"r"(mstatus & 8u) : "memory");

  uint64_t screen = st.screen_on_time;
  if (st.screen_on) {
    screen += esp32c6_systimer_now() - st.screen_on_since;
  }
  pbl_shell_print(sh, "-- screen on    %9" PRIu32 " ms %5" PRIu32 " %%x100, %" PRIu32 " /h",
                  prv_ms(screen), prv_pct100(prv_ms(screen), elapsed_ms),
                  prv_per_hour(st.screen_ons, elapsed_ms));
  pbl_shell_print(sh,
                  "-- light sleep  %9" PRIu32 " ms %5" PRIu32 " %%x100, %" PRIu32 " /h, %" PRIu32
                  " rejected",
                  prv_ms(st.light_time), prv_pct100(prv_ms(st.light_time), elapsed_ms),
                  prv_per_hour(st.light_sleeps, elapsed_ms), st.light_rejects);
  pbl_shell_print(sh, "-- light sleep ended by (bit: /h)");
  for (unsigned i = 0; i < WAKE_CAUSE_BITS; i++) {
    if (st.wake_cause[i] != 0U) {
      pbl_shell_print(sh, "  bit %2u %s %8" PRIu32, i,
                      i == 2    ? "gpio    "
                      : i == 10 ? "bt      "
                      : i == 4  ? "lp timer"
                                : "        ",
                      prv_per_hour(st.wake_cause[i], elapsed_ms));
    }
  }
  pbl_shell_print(sh, "-- wfi instead of light sleep   ms  %%x100      /h");
  for (unsigned i = 0; i < WFI_REASONS; i++) {
    if (st.wfi_count[i] != 0U) {
      pbl_shell_print(sh, "%-16s %9" PRIu32 " %5" PRIu32 " %8" PRIu32, s_wfi_reason_names[i],
                      prv_ms(st.wfi_time[i]), prv_pct100(prv_ms(st.wfi_time[i]), elapsed_ms),
                      prv_per_hour(st.wfi_count[i], elapsed_ms));
    }
  }
}

void pbl_soc_power_stats_reset(void) {
  const bool on = s_stats.screen_on;
  memset(&s_stats, 0, sizeof(s_stats));
  s_stats.screen_on = on;
  s_stats.screen_on_since = esp32c6_systimer_now();
}
#else
void esp32c6_power_stats_screen(bool on) {
}
#endif

// ---- stubs this SoC has no hardware for ------------------------------------

void dump_current_runtime_stats(void) {}
void mcu_fpu_cleanup(void) {}

#ifndef CONFIG_WATCHDOG
struct pbl_mcu_reboot_reason watchdog_clear_reset_flag(void) { return (struct pbl_mcu_reboot_reason){0}; }
#endif

