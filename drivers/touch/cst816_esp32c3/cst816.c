/* SPDX-FileCopyrightText: 2025 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The ESP32-C3 board's CST816 driver, forked from drivers/touch/cst816 so
//! that driver stays as upstream has it for the boards that use it.

#include <pbl/kernel/time.h>
#include "pbl/kernel/sched.h"
#include "board/board.h"
#include <pbl/drivers/exti.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/rtc.h>
#include <pbl/drivers/touch.h>
#include <pbl/drivers/touch/cst816_esp32c3/cst816.h>
#include "pbl/services/light.h"
#include "kernel/events.h"
#include <pbl/kernel/delay.h>
#include "pbl/kernel/types.h"
#include "pbl/services/analytics/analytics.h"
#include "pbl/services/regular_timer.h"
#include "pbl/services/new_timer/new_timer.h"
#include "pbl/services/touch/touch.h"
#include "pbl/services/system_task.h"
#include <pbl/logging/logging.h>
#include "pbl/util/math.h"
#include "process_management/arm_thumb_interp.h"
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>

#include <errno.h>


PBL_LOG_MODULE_DEFINE(driver_touch_cst816, CONFIG_DRIVER_TOUCH_LOG_LEVEL);

#define CST816_RESET_CYCLE_TIME       10  /* ms */
#define CST816_POR_DELAY_TIME         110 /* ms */
#define CST816_REG_WR_DELAY_TIME      2   /* ms */
#define CST816_FW_CHECKSUM_CAL_TIME   500 /* ms */

#define CST816_POWER_MODE_REG         0xE5
#define CST816_POWER_MODE_SLEEP       0x03

/* IrqCtl (0xFA): controls INT pin behaviour.
 * EnTouch pulses INT per report while a finger is held, EnChange on each
 * down/up transition, EnMotion when the chip recognizes a gesture. */
#define CST816_IRQ_CTL_REG            0xFA
#define CST816_IRQ_CTL_EN_MOTION      (1 << 4)
#define CST816_IRQ_CTL_EN_CHANGE      (1 << 5)
#define CST816_IRQ_CTL_EN_TOUCH       (1 << 6)
#define CST816_CHIP_ID_REG            0xA7
#define CST816_FW_VERSION_REG         0xA9
#define CST816_TOUCH_DATA_REG         0x02
#define CST816_TOUCH_DATA_SIZE        5
#define CST816_GESTURE_ID             0x01
#define CST816_GESTURE_NONE           0x00
#define CST816_GESTURE_UP             0x01
#define CST816_GESTURE_DOWN           0x02
#define CST816_GESTURE_RIGHT          0x03
#define CST816_GESTURE_LEFT           0x04
#define CST816_GESTURE_CLICK          0x05
#define CST816_GESTURE_DOUBLE_CLICK   0x0B
#define CST816_GESTURE_LONG_PRESS     0x0C

#define CST816_BOOT_MODE_REG          0xA001
#define CST816_BOOT_MODE_CMD          0xAB
#define CST816_BOOT_FLAG_REG          0xA003
#define CST816_BOOT_FLAG_VAL          0xC1
#define CST816_FW_START_ADDR_REG      0xA014
#define CST816_FW_PAGE_REG            0xA018
#define CST816_FW_PAGE_SIZE           512
#define CST816_FW_PAGE_DONE           0xA004
#define CST816_FW_PAGE_STATE          0xA005
#define CST816_BOOT_EXIT_REG          0xA006
#define CST816_BOOT_EXIT_VAL          0xEE
#define CST816_FW_PAGE_READY          0x55
#define CST816_FW_WR_TIME             100 /* ms */
#define CST816_FW_CHECKSUM_REG        0xA008
#define CST816_FW_VER_INFO_INDEX      (-11)

/* Workaround: the CST816 occasionally wedges and stops asserting its INT line.
 * If no touch activity is seen between two watchdog checks, hard-reset it. */
#define CST816_WATCHDOG_PERIOD_MIN    30

/* The chip stays awake for 2s after a wake; an interrupt seen >=2s after the
 * previous one therefore marks a fresh sleep->awake transition. */
#define CST816_WAKE_SPACING_MS        2000

/* If INT is still asserted after an I2C read (chip in continuous-report mode),
 * defer re-arming by this many ms to avoid an ISR spin loop. */
#define CST816_REARM_DELAY_MS         10

/* Injection fallback (navigation off): travel that makes a contact a swipe rather than a tap, and
 * the longest contact still read as a tap. Deliberately looser than the recognizers' thresholds --
 * there is no straightness or speed test here, just which way the finger went. */
#define CST816_INJECT_SWIPE_MIN_PX    25
#define CST816_INJECT_TAP_MAX_MS      500

/* Silence that ends a contact when the liftoff report is lost. Long enough to outlast the gap
 * between reports (the re-arm delay plus the I2C read), short enough that the gesture still lands
 * while the finger remembers making it. */
#define CST816_CONTACT_TIMEOUT_MS     120

static bool s_callback_scheduled = false;
//! Tracks what the touch service was last told, so a contact closed by timeout can retract it.
static bool s_finger_down = false;
#ifdef CONFIG_TOUCH_ONLY_INPUT
//! One synthetic button per contact, decided from where the finger started and where it left.
static bool s_contact_active = false;
static GPoint s_contact_start;
static GPoint s_contact_last;
static uint64_t s_contact_start_ticks;
static TimerID s_contact_timer = TIMER_INVALID_ID;

#endif
static bool s_tick_running = false;
static bool s_enabled = false;
static bool s_reset_scheduled = false;
static bool s_activity_since_check = false;
static uint64_t s_last_irq_ticks = 0;
static PBL_MUTEX_DEFINE(s_i2c_lock);
static TimerID s_rearm_timer = TIMER_INVALID_ID;

void cst816_set_tick_running(void) { s_tick_running = true; }

void cst816_post_tick_init(void) {
  /* Late enough in the boot that a host which just reset the watch is attached and listening,
   * unlike the boot diagnostics. Says nothing unless a guest app was running when the watch last
   * stopped responding. */
  arm_interp_report_last_crumb();
  s_rearm_timer = new_timer_create();
  s_contact_timer = new_timer_create();
}

static void prv_exti_cb(void);
static void cst816_hw_reset(void);
static void prv_watchdog_cb(void *data);
static void prv_process_pending_messages(void *context);

/* NewTimer callback — re-arms the EXTI after the deferred delay. */
static void prv_rearm_cb(void *unused) {
  if (s_enabled) {
    exti_enable(CST816->int_exti);
  }
}

static RegularTimerInfo s_watchdog_timer = {
  .cb = prv_watchdog_cb,
};

static bool prv_read_data(uint8_t register_address, uint8_t *result, uint16_t size) {
  pbl_mutex_lock(&s_i2c_lock, PBL_FOREVER);
  bool rv = pbl_i2c_write(CST816->i2c, &register_address, 1) == 0;
  if (rv) {
    rv = pbl_i2c_read(CST816->i2c, result, size) == 0;
  }
  pbl_mutex_unlock(&s_i2c_lock);
  return rv;
}

static bool prv_write_data(uint8_t register_address, const uint8_t *datum, uint16_t size) {
  pbl_mutex_lock(&s_i2c_lock, PBL_FOREVER);
  uint8_t data[size + 1];
  data[0] = register_address;
  memcpy(&data[1], datum, size);
  bool rv = pbl_i2c_write(CST816->i2c, data, size + 1) == 0;
  pbl_mutex_unlock(&s_i2c_lock);
  return rv;
}


static void cst816_hw_reset(void) {
  pbl_mutex_lock(&s_i2c_lock, PBL_FOREVER);
  gpio_output_set(&CST816->reset, true);
  if (s_tick_running) {
    pbl_sleep_ms(CST816_RESET_CYCLE_TIME);
  } else {
    for (volatile int i = 0; i < 50000; i++) {}
  }
  gpio_output_set(&CST816->reset, false);
  if (s_tick_running) {
    pbl_sleep_ms(CST816_POR_DELAY_TIME);
  } else {
    for (volatile int i = 0; i < 550000; i++) {}
  }
  pbl_mutex_unlock(&s_i2c_lock);
}

static void prv_set_enabled(bool enabled);

static int prv_init(const struct pbl_touch *touch) {
  uint8_t chip_id;
  uint8_t fw_version;
  bool rv;

  /* s_rearm_timer created post-tick in cst816_post_tick_init() */

  gpio_output_init(&CST816->reset, GPIO_OType_PP);

  cst816_hw_reset();

  rv = prv_read_data(CST816_CHIP_ID_REG, &chip_id, 1);
  if (!rv) {
    PBL_LOG_ERR("Could not read CST816 chip ID");
    return -ENODEV;
  }

  rv = prv_read_data(CST816_FW_VERSION_REG, &fw_version, 1);
  if (!rv) {
    PBL_LOG_ERR("Could not read CST816 firmware version");
    return -ENODEV;
  }

  PBL_LOG_DBG("CST816 firmware: 0x%02X", fw_version);

  // initialize exti
  exti_configure_pin(CST816->int_exti, ExtiTrigger_Falling, prv_exti_cb);

  prv_set_enabled(false);
  return 0;
}


//! End the contact and emit the button it stood for. Called from the liftoff report and, when that
//! report never arrives, from the idle timeout below.
static void prv_close_contact(void) {
  if (!s_contact_active) {
    return;
  }
  s_contact_active = false;

  const int16_t dx = s_contact_last.x - s_contact_start.x;
  const int16_t dy = s_contact_last.y - s_contact_start.y;
  const int32_t adx = ABS(dx);
  const int32_t ady = ABS(dy);
  const uint32_t held_ms =
      (uint32_t)(((pbl_uptime_ticks() - s_contact_start_ticks) * 1000) / PBL_TICK_HZ);

  ButtonId inject_button = NUM_BUTTONS; /* sentinel: no injection */
  if (MAX(adx, ady) >= CST816_INJECT_SWIPE_MIN_PX) {
    if (adx > ady) {
      inject_button = (dx > 0) ? BUTTON_ID_BACK : BUTTON_ID_SELECT;
    } else {
      inject_button = (dy < 0) ? BUTTON_ID_UP : BUTTON_ID_DOWN;
    }
  } else if (held_ms <= CST816_INJECT_TAP_MAX_MS) {
    inject_button = BUTTON_ID_SELECT;
  }

  if (inject_button < NUM_BUTTONS) {
    PebbleEvent down = { .type = PEBBLE_BUTTON_DOWN_EVENT, .button.button_id = inject_button };
    PebbleEvent up   = { .type = PEBBLE_BUTTON_UP_EVENT,   .button.button_id = inject_button };
    /* Post DOWN+UP atomically: suspend the scheduler so KernelMain cannot preempt between the two
     * sends and see a half-finished press. */
    pbl_sched_lock();
    event_put_isr(&down);
    event_put_isr(&up);
    pbl_sched_unlock();
  }
}

//! The finger left and we never heard about it. Between the I2C read and the deferred re-arm the
//! interrupt is masked, so a liftoff edge that falls in that window is gone for good: the contact
//! would stay open, the next swipe would be appended to it, and the delta measured from a stale
//! touchdown -- which is a gesture that does nothing, or the wrong one. Close it on silence.
static void prv_contact_timeout_worker(void *unused) {
  if (s_finger_down) {
    s_finger_down = false;
    touch_handle_update(TouchState_FingerUp, s_contact_last.x, s_contact_last.y);
  }
  prv_close_contact();
}

static void prv_contact_timeout_cb(void *unused) {
  system_task_add_callback(prv_contact_timeout_worker, NULL);
}

static void prv_process_pending_messages(void* context) {
  bool rv;

  // Any interrupt means the chip is alive; pet the idle watchdog.
  s_activity_since_check = true;

  // Count interrupts spaced >=2s apart as sleep->awake transitions.
  uint64_t now = pbl_uptime_ticks();
  if (now - s_last_irq_ticks >= pbl_ms_to_ticks(CST816_WAKE_SPACING_MS)) {
    PBL_ANALYTICS_ADD(touch_driver_wake_cnt, 1);
  }
  s_last_irq_ticks = now;

  uint8_t id;
  rv = prv_read_data(CST816_GESTURE_ID, &id, 1);
  if (!rv) {
    PBL_LOG_ERR("Failed to read gesture ID, trying to recover");
    touch_handle_update(TouchState_FingerUp, 0, 0);
    exti_disable(CST816->int_exti);
    prv_set_enabled(true);
    return;
  }

  uint8_t data[CST816_TOUCH_DATA_SIZE] = {0};
  rv = prv_read_data(CST816_TOUCH_DATA_REG, data, CST816_TOUCH_DATA_SIZE);
  if (!rv) {
    PBL_LOG_ERR("Failed to read touch data, trying to recover");
    touch_handle_update(TouchState_FingerUp, 0, 0);
    exti_disable(CST816->int_exti);
    prv_set_enabled(true);
    return;
  }

  uint8_t press = data[0] & 0x0F;
  GPoint point = {
    .x = (((uint16_t)(data[1] & 0x0F)) << 8) | data[2],
    .y = (((uint16_t)(data[3] & 0X0F)) << 8) | data[4],
  };

  if (CST816->invert_x_axis) {
    point.x = CST816->max_x - point.x;
  }

  if (CST816->invert_y_axis) {
    point.y = CST816->max_y - point.y;
  }

  /* Wake the screen on any gesture. Most of them also inject a button event,
   * which the launcher turns into light_button_pressed(), but double-tap and
   * long-press do not -- and a touch that lights nothing up feels broken. */
  if (id != CST816_GESTURE_NONE) {
    light_enable_interaction();
  }


  /* The chip's tap and double-tap go through as gestures. Its swipes do not:
   * upstream's recognizers derive pans, flings and swipes from the sample
   * stream below, and a chip-reported swipe arriving alongside them would
   * double up on every scroll.
   *
   * Nothing is injected as a button any more. The recognizers emit UP, DOWN,
   * SELECT and BACK themselves once touch navigation has the samples, which is
   * what makes fling, rubber-band overscroll and the drag scrollbar work --
   * none of which a synthetic button press can express. */
  switch (id) {
    case CST816_GESTURE_CLICK:
      touch_handle_gesture(TouchGesture_Tap, point.x, point.y);
      break;
    case CST816_GESTURE_DOUBLE_CLICK:
      touch_handle_gesture(TouchGesture_DoubleTap, point.x, point.y);
      break;
    default:
      break;
  }

#ifdef CONFIG_TOUCH_ONLY_INPUT
  /* Touch navigation off: no twin is subscribed, so the sample stream below reaches nobody, and a
   * watch with no buttons would have no input at all. Fall back to what this board did before the
   * recognizers existed -- one button press per gesture.
   *
   * The direction comes from the samples, not from the chip's own gesture register. That register
   * only latches when the chip's recognizer fires, and with the interrupt re-armed on a delay the
   * one report carrying it is often the one we miss -- which is a swipe that does nothing. The
   * touchdown-to-liftoff travel is in hand either way, and reading it here costs nothing.
   *
   * Coordinates are already in the display's frame (the driver applies invert_x_axis above), so a
   * positive dx is a finger moving left to right: BACK. Negative dy is a finger moving up: UP. */
  /* Quiet while the foreground app owns touch itself. An app that subscribed to raw touch is
   * already acting on the same finger -- injecting a button on top of that presses a key AND
   * navigates, which is the interference the Tier-2 bridge avoids for the same reason
   * (touch_nav_app_bridge_disabled). */
  if (touch_service_is_globally_enabled() && !touch_nav_enabled() && !touch_has_app_subscribers()) {
    if (press == 0x01) {
      if (!s_contact_active) {
        s_contact_active = true;
        s_contact_start = point;
        s_contact_start_ticks = now;
      }
      s_contact_last = point;
    } else {
      prv_close_contact();
    }
  } else {
    s_contact_active = false;
  }
#endif

  if (press == 0x01) {
    s_finger_down = true;
    touch_handle_update(TouchState_FingerDown, point.x, point.y);
    /* Restart the silence timer: whichever report is the last one we see, the contact still ends. */
    if (s_contact_timer != TIMER_INVALID_ID) {
      new_timer_start(s_contact_timer, CST816_CONTACT_TIMEOUT_MS, prv_contact_timeout_cb, NULL, 0);
    }
  } else {
    s_finger_down = false;
    if (s_contact_timer != TIMER_INVALID_ID) {
      new_timer_stop(s_contact_timer);
    }
    touch_handle_update(TouchState_FingerUp, point.x, point.y);
  }

  /* Defer re-arm via a short timer. The CST816 generates a falling edge on
   * INT after each I2C read (data-consumed pulse), which arrives after MIE
   * is restored in exti_enable. Immediate re-arm catches that edge and spins
   * the ISR/callback loop, starving the render pump. A 20ms deferral lets the
   * pulse settle before re-arming. */
  if (s_rearm_timer != TIMER_INVALID_ID) {
    new_timer_start(s_rearm_timer, CST816_REARM_DELAY_MS, prv_rearm_cb, NULL, 0);
  } else {
    exti_enable(CST816->int_exti);
  }

  /* Clear flag here — AFTER re-arm — so any ISR entries during the I2C read
   * above are blocked by the flag and do not schedule spurious callbacks. */
  s_callback_scheduled = false;
}

static void prv_exti_cb(void) {
  exti_disable(CST816->int_exti);

  if (s_callback_scheduled) {
    return;
  }

  system_task_add_callback_from_isr(prv_process_pending_messages, nullptr);
  s_callback_scheduled = true;
}

// Runs on the system task: the actual recovery reset (cst816_hw_reset() sleeps
// ~120ms, so it must not run on the regular-timer task).
static void prv_idle_reset_worker(void *context) {
  s_reset_scheduled = false;
  if (!s_enabled) {
    return;
  }

  exti_disable(CST816->int_exti);
  cst816_hw_reset();
  s_callback_scheduled = false;
  s_activity_since_check = true;
  exti_enable(CST816->int_exti);
}

// Runs on the regular-timer (NewTimers) task; keep it cheap, just offload.
static void prv_watchdog_cb(void *data) {
  if (!s_enabled || s_reset_scheduled) {
    return;
  }

  if (s_activity_since_check) {
    s_activity_since_check = false;
    return;
  }

  /* No interrupt since the last check. If a callback is still outstanding the
   * chip is not wedged -- KernelBG has not drained it -- and the exti is
   * disabled until it does. That is its own kind of stuck: nothing re-arms the
   * line, so no further interrupt can arrive to prove the sensor is alive, and
   * the reset below would be scheduled onto the same queue that is not
   * draining. Clear the gate and re-arm here, on the timer task, so the driver
   * recovers without depending on KernelBG. */
  if (s_callback_scheduled) {
    s_callback_scheduled = false;
    exti_enable(CST816->int_exti);
    s_activity_since_check = true;
    return;
  }

  s_reset_scheduled = true;
  system_task_add_callback(prv_idle_reset_worker, NULL);
}

static void prv_set_enabled(bool enabled) {
#ifdef CONFIG_TOUCH_ALWAYS_ON
  /* Where touch doubles as the button input it must stay powered. The service
   * layer disables it whenever no app subscribes to touch events -- the
   * settings page, for one -- which would take the buttons with it. */
  if (!enabled) {
    return;
  }
#endif
  cst816_hw_reset();

  if (enabled) {
    /* Drain any pending touch data so the chip de-asserts INT before we
     * enable the interrupt line.  If this read is omitted, the chip may hold
     * INT low from the reset pulse and immediately re-trigger the ISR. */
    { uint8_t id = 0;
      prv_read_data(CST816_GESTURE_ID, &id, 1);
      uint8_t data[CST816_TOUCH_DATA_SIZE] = {0};
      prv_read_data(CST816_TOUCH_DATA_REG, data, CST816_TOUCH_DATA_SIZE);
    }

    /* Report while the finger moves, not just on down/up: the recognizers
     * derive pans, flings and swipes from position updates, and a stream that
     * stops at touchdown gives them nothing to measure. The ISR rate this
     * costs is bounded by the deferred re-arm below. */
    { uint8_t irq_ctl = CST816_IRQ_CTL_EN_TOUCH | CST816_IRQ_CTL_EN_CHANGE |
                        CST816_IRQ_CTL_EN_MOTION;
      prv_write_data(CST816_IRQ_CTL_REG, &irq_ctl, 1);
    }
    exti_enable(CST816->int_exti);
    s_enabled = true;
    s_activity_since_check = true;
    if (!regular_timer_is_scheduled(&s_watchdog_timer)) {
      regular_timer_add_multiminute_callback(&s_watchdog_timer, CST816_WATCHDOG_PERIOD_MIN);
    }
  } else {
    s_enabled = false;
    if (regular_timer_is_scheduled(&s_watchdog_timer)) {
      regular_timer_remove_callback(&s_watchdog_timer);
    }
    uint8_t data = CST816_POWER_MODE_SLEEP;
    prv_write_data(CST816_POWER_MODE_REG, &data, 1);
    exti_disable(CST816->int_exti);
  }
}

static int prv_enable(const struct pbl_touch *touch) {
  prv_set_enabled(true);
  return 0;
}

static int prv_disable(const struct pbl_touch *touch) {
  prv_set_enabled(false);
  return 0;
}

static const struct pbl_touch_ops s_ops = {
  .init = prv_init,
  .enable = prv_enable,
  .disable = prv_disable,
};

/* Samples go straight to the touch service, so the class properties stay at their defaults. */
PBL_TOUCH_STATE_DEFINE(pbl_touch_cst816_esp32c3);
const struct pbl_touch pbl_touch_cst816_esp32c3 =
    PBL_TOUCH_INIT(pbl_touch_cst816_esp32c3, "touch", &esp32c3_i2c0.bus.dev, &s_ops);
PBL_DEVICE_REGISTER(pbl_touch_cst816_esp32c3, &pbl_touch_cst816_esp32c3.dev);
