/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * FocalTech FT3168 capacitive touch controller, on the ESP32-C6 AMOLED board's
 * shared I2C bus at 0x38.
 *
 * Structured after drivers/touch/cst816/cst816.c but much smaller, because
 * two of that driver's three jobs do not apply: there is no firmware blob to
 * flash (so no boot-mode address, no checksum dance) and no gesture engine in
 * the chip worth reading (so taps and swipes come from the recognizers in
 * services/touch rather than from a GEST_ID register).
 *
 * What does carry over is the deferred read. The INT line is masked in the
 * EXTI callback and re-armed from a timer rather than being read in the
 * handler, because the read is an I2C transaction and the C3 showed what
 * happens when touch work runs at interrupt priority on this family.
 */

#include <pbl/kernel/time.h>
#include "applib/graphics/gtypes.h"
#include "pbl/kernel/mutex.h"
#include "pbl/kernel/sched.h"
#include <pbl/board.h>
#include <pbl/drivers/exti.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/rtc.h>
#include <pbl/drivers/touch.h>
#include <pbl/drivers/touch/ft3168/ft3168.h>
#include "kernel/events.h"
#include <pbl/kernel/delay.h>
#include "pbl/kernel/types.h"
#include <pbl/kernel/delay.h>
#include "pbl/services/light.h"
#include <pbl/kernel/work.h>
#include "pbl/services/touch/touch.h"
#include <pbl/logging/logging.h>
#include "pbl/util/math.h"
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>

#include <errno.h>
#include <string.h>

PBL_LOG_MODULE_DEFINE(driver_touch_ft3168, CONFIG_DRIVER_TOUCH_LOG_LEVEL);

/*
 * FocalTech register map, the one the FT5x06/FT6x36/FT3x68 parts share.
 *
 * TODO: confirm CHIP_ID's expected value for this exact part. The map itself
 * is the family's and is not in doubt; the ID byte is, and the driver only
 * logs it rather than gating on it for that reason.
 */
#define FT3168_DEV_MODE       0x00
#define FT3168_GEST_ID        0x01
#define FT3168_TD_STATUS      0x02  /* low nibble: number of active contacts */
#define FT3168_P1_XH          0x03  /* [7:6] event flag, [3:0] x high nibble */
#define FT3168_P1_XL          0x04
#define FT3168_P1_YH          0x05  /* [3:0] y high nibble */
#define FT3168_P1_YL          0x06
#define FT3168_ID_G_MODE      0xA4  /* 0: INT held low while touched, 1: pulse per report */
#define FT3168_PWR_MODE       0xA5
#define FT3168_CHIP_ID        0xA3
#define FT3168_FW_VERSION     0xA6
#define FT3168_VENDOR_ID      0xA8

#define FT3168_PWR_MODE_MONITOR 0x01
#define FT3168_PWR_MODE_SLEEP   0x03

/* P1_XH[7:6]: 0 press down, 1 lift up, 2 contact, 3 no event */
#define FT3168_EVENT_PRESS_DOWN 0x0
#define FT3168_EVENT_LIFT_UP    0x1
#define FT3168_EVENT_CONTACT    0x2

#define FT3168_TOUCH_DATA_REG   FT3168_P1_XH
#define FT3168_TOUCH_DATA_SIZE  4

#define FT3168_RESET_CYCLE_TIME 10  /* ms */
#define FT3168_POR_DELAY_TIME   200 /* ms, FocalTech parts are slow to boot */

/*
 * The sensor is read on a deferred interrupt and re-armed afterwards, which
 * sets the sample rate the recognizers actually see.
 *
 * This was 20 ms, copied from the C3 with a note to tune it once there was
 * hardware. The C3 needs it for a reason that does not apply here: the CST816
 * emits a falling edge of its own after each I2C read -- a data-consumed pulse
 * -- and re-arming immediately catches that edge and spins the ISR/callback
 * loop. The FT3168 has no such pulse. ID_G_MODE reads 1 on this board, so the
 * chip pulses INT once per report and nothing else, and every report that
 * arrives while the interrupt is masked is simply thrown away.
 *
 * Re-arm straight after the read instead. That drops the mask window and a
 * whole timer hop -- the deferred re-arm had to be scheduled, then run, before
 * the next report could even be noticed -- which together were most of the
 * per-sample cost.
 */
#define FT3168_REARM_DELAY_MS   0

/*
 * With the screen dark, a contact that outlasts a tap can only end as a swipe
 * or nothing, and a sleeve or a blanket resting on the glass is such a contact:
 * worn, it kept the chip reporting 24 times a second for hours, each one a wake
 * and an I2C read. Past this long, read it at the slow rate instead. Reports
 * closer together than the gap count as one burst.
 */
#define FT3168_DARK_BURST_MS 1000
#define FT3168_DARK_POLL_MS  500
#define FT3168_BURST_GAP_MS  1000

static bool s_enabled;
static bool s_tick_running;
static PBL_MUTEX_DEFINE(s_i2c_lock);

static bool s_contact_active;
static GPoint s_contact_last;

/*
 * Bringup counters, read over JTAG. Touch works but feels slow, and the two
 * candidate explanations need telling apart by measurement rather than
 * argument: either the interrupt only fires once per gesture (the chip holding
 * INT asserted against a falling-edge EXTI), or it fires often and the samples
 * are arriving late. g_ft3168_irqs counts edges, g_ft3168_samples counts
 * completed reads; their ratio over one swipe answers it.
 */
volatile uint32_t g_ft3168_irqs;
volatile uint32_t g_ft3168_samples;
volatile uint32_t g_ft3168_contact_ms;  /* total time a finger was down */
volatile uint8_t g_ft3168_regs[6];  /* A3 id, A4 mode, A5 pwr, A6 fw, A8 vendor, ok */

static uint64_t s_measure_start_ticks;

/*
 * Gesture derivation.
 *
 * This part has no gesture engine, so taps and swipes are classified here from
 * the travel and duration of one contact. Thresholds match the C3's: its 25px
 * is in a 240-wide render frame, and the render frame here is 205 wide over
 * twice as many glass pixels, so the same number is a comparable fraction of a
 * swipe either way.
 */
#define FT3168_SWIPE_MIN_PX        25
#define FT3168_TAP_MAX_MS          500
//! Second tap within this long of the first is a double tap.
#define FT3168_DOUBLE_TAP_GAP_MS   400

static bool s_gesture_active;
static GPoint s_gesture_start;
static uint64_t s_gesture_start_ticks;
static uint64_t s_last_tap_ticks;
#ifdef CONFIG_TOUCH_ONLY_INPUT
//! Decided when the contact opens: whether this one may stand in for a button.
static bool s_inject_allowed;
#endif

static void prv_exti_cb(void);
static void prv_process_pending_messages(void *context);

void ft3168_set_tick_running(void) { s_tick_running = true; }


static bool prv_read_data(uint8_t reg, uint8_t *result, uint16_t size) {
  pbl_mutex_lock(&s_i2c_lock, PBL_FOREVER);
  const struct pbl_i2c_dev *port = FT3168->i2c;
  bool rv = (pbl_i2c_write(port, &reg, 1) == 0);
  if (rv) {
    rv = (pbl_i2c_read(port, result, size) == 0);
  }
  pbl_mutex_unlock(&s_i2c_lock);
  return rv;
}

static bool prv_write_data(uint8_t reg, uint8_t value) {
  pbl_mutex_lock(&s_i2c_lock, PBL_FOREVER);
  const struct pbl_i2c_dev *port = FT3168->i2c;
  uint8_t buf[2] = { reg, value };
  bool rv = (pbl_i2c_write(port, buf, sizeof(buf)) == 0);
  pbl_mutex_unlock(&s_i2c_lock);
  return rv;
}

/*
 * Wait, whether or not the scheduler can sleep for us.
 *
 * The reset-release delay used to be `if (s_tick_running) pbl_sleep_ms(...)`, and
 * s_tick_running is not set until board_launcher_post_init() -- long after
 * touch_sensor_init() runs. So the delay was skipped exactly when it mattered
 * and the controller was read microseconds after its reset line was released.
 * A FocalTech part needs on the order of 200 ms to come up.
 */
static void prv_delay_ms(uint32_t ms) {
  if (s_tick_running) {
    pbl_sleep_ms((int)ms);
  } else {
    /* pbl_busy_wait_us() busy-waits on SYSTIMER, which the ROM leaves running, so it
     * works before the kernel tick does. */
    pbl_busy_wait_us(ms * 1000u);
  }
}

static void prv_hw_reset(void) {
  /*
   * gpio_output_set()'s second argument is "asserted", and this pin is
   * configured active_high = false -- so passing true drives it LOW, which is
   * reset held, and false drives it high, which is reset released.
   *
   * An earlier version called set(true), set(false), set(true) and ended with
   * the line low, i.e. with the controller parked in reset. Every I2C read
   * then failed, which looked like a dead bus: the chip simply was not running.
   * Confirmed at the pad over JTAG -- GPIO10 read low.
   */
  gpio_output_set(&FT3168->reset, true);   /* assert: pin low */
  prv_delay_ms(FT3168_RESET_CYCLE_TIME);
  gpio_output_set(&FT3168->reset, false);  /* release: pin high */
  prv_delay_ms(FT3168_POR_DELAY_TIME);
}

/* Re-arms the EXTI after the deferred delay. */
static void prv_rearm_now(void) {
  if (s_enabled) {
    exti_enable(FT3168->int_exti);
  }
}

static void prv_rearm_work(struct pbl_work *work) {
  prv_rearm_now();
}

static PBL_DELAYED_WORK_DEFINE(s_rearm, prv_rearm_work);

static void prv_read_work(struct pbl_work *work) {
  prv_process_pending_messages(nullptr);
}

static PBL_WORK_DEFINE(s_read, prv_read_work);

static uint64_t s_burst_start_ticks;
static uint64_t s_last_sample_ticks;

static void prv_poll_work(struct pbl_work *work) {
  if (s_enabled) {
    prv_process_pending_messages(nullptr);
  }
}

static PBL_DELAYED_WORK_DEFINE(s_poll, prv_poll_work);

static uint32_t prv_ticks_to_ms(uint64_t ticks) {
  return (uint32_t)((ticks * 1000) / PBL_TICK_HZ);
}

//! Notes a report, and returns whether this burst has gone on long enough in the dark.
static bool prv_dark_burst(void) {
  const uint64_t now = pbl_uptime_ticks();
  if (s_last_sample_ticks == 0 ||
      prv_ticks_to_ms(now - s_last_sample_ticks) > FT3168_BURST_GAP_MS) {
    s_burst_start_ticks = now;
  }
  s_last_sample_ticks = now;
  return prv_ticks_to_ms(now - s_burst_start_ticks) >= FT3168_DARK_BURST_MS && !light_is_on();
}

static void prv_exti_cb(void) {
  g_ft3168_irqs++;
  /* Mask first: the chip holds INT asserted for as long as there is data, so
   * leaving it enabled re-enters this handler before the read has run. */
  exti_disable(FT3168->int_exti);
  pbl_work_submit_boosted(&pbl_sys_workq, &s_read);
}

static void prv_rearm(void) {
  if (prv_dark_burst()) {
    /* Masked until then. While a contact lasts, the poll reads it, since the
     * lift's own report would be missed; otherwise the next report will do. */
    if (s_contact_active) {
      pbl_delayed_work_reschedule(&pbl_sys_workq, &s_poll, PBL_MSEC(FT3168_DARK_POLL_MS));
    } else {
      pbl_delayed_work_reschedule(&pbl_sys_workq_high, &s_rearm, PBL_MSEC(FT3168_DARK_POLL_MS));
    }
  } else if (FT3168_REARM_DELAY_MS > 0) {
    pbl_delayed_work_reschedule(&pbl_sys_workq_high, &s_rearm, PBL_MSEC(FT3168_REARM_DELAY_MS));
  } else {
    /* Straight back on: this runs at the end of the read, on the system work queue,
     * so the data has already been drained and any edge the chip raises from
     * here is a new report. */
    prv_rearm_now();
  }
}

/*
 * Close the contact: classify it, wake the screen, and report the gesture.
 *
 * The wake is the point. On the idle watchface with the light off,
 * touch_session_is_active() is false -- not armed, watchface running, no modal,
 * light off -- so kernel/event_loop.c skips light_touch_down() and touch does
 * nothing at all. That gate exists so a pocket graze cannot wake the watch, and
 * on a watch with buttons a button arms the session. This one has none, so the
 * dark watchface was unwakeable.
 *
 * The C3 solves it in its driver, not in the service: the CST816 reports
 * gestures from its own engine and cst816.c calls light_enable_interaction()
 * directly on any of them, with the note that "a touch that lights nothing up
 * feels broken". This part has no gesture engine, so do the same off a gesture
 * classified here. Deliberate gestures only, so a graze still does not wake it.
 *
 * touch_handle_gesture() matters separately: it is driver-reported, and nothing
 * on this board reported it, so PEBBLE_GESTURE_EVENT was never posted and the
 * BacklightTouchWake pref -- double tap by default -- could never fire either.
 */
static void prv_close_contact(void) {
  if (!s_gesture_active) {
    return;
  }
  s_gesture_active = false;

  const int16_t dx = s_contact_last.x - s_gesture_start.x;
  const int16_t dy = s_contact_last.y - s_gesture_start.y;
  const int32_t adx = PBL_ABS(dx);
  const int32_t ady = PBL_ABS(dy);
  const uint64_t now = pbl_uptime_ticks();
  const uint32_t held_ms =
      (uint32_t)(((now - s_gesture_start_ticks) * 1000) / PBL_TICK_HZ);

  const bool is_swipe = (PBL_MAX(adx, ady) >= FT3168_SWIPE_MIN_PX);
  const bool is_tap = !is_swipe && (held_ms <= FT3168_TAP_MAX_MS);

  if (!is_swipe && !is_tap) {
    /* Neither: a long motionless hold, or a graze. Leave the screen alone. */
    return;
  }

  /* Wake first, so the screen is already coming up as the gesture is acted on. */
  light_enable_interaction();

  if (is_tap) {
    const uint32_t since_last_ms =
        (s_last_tap_ticks == 0)
            ? UINT32_MAX
            : (uint32_t)(((now - s_last_tap_ticks) * 1000) / PBL_TICK_HZ);
    const bool is_double = (since_last_ms <= FT3168_DOUBLE_TAP_GAP_MS);

    touch_handle_gesture(is_double ? TouchGesture_DoubleTap : TouchGesture_Tap,
                         s_contact_last.x, s_contact_last.y);
    /* Start a fresh pair after a double, so three taps are not two doubles. */
    s_last_tap_ticks = is_double ? 0 : now;
  }

#ifdef CONFIG_TOUCH_ONLY_INPUT
  if (!s_inject_allowed) {
    return;
  }

  ButtonId button;
  if (is_swipe) {
    /* Coordinates are already in the display's frame, so a positive dx is a
     * finger travelling left to right: BACK. Negative dy is upwards: UP. */
    if (adx > ady) {
      button = (dx > 0) ? BUTTON_ID_BACK : BUTTON_ID_SELECT;
    } else {
      button = (dy < 0) ? BUTTON_ID_UP : BUTTON_ID_DOWN;
    }
  } else {
    button = BUTTON_ID_SELECT;
  }

  PebbleEvent down = { .type = PEBBLE_BUTTON_DOWN_EVENT, .button.button_id = button };
  PebbleEvent up = { .type = PEBBLE_BUTTON_UP_EVENT, .button.button_id = button };
  /* Post both with the scheduler suspended, so KernelMain cannot run between
   * them and see a press that never ends. */
  pbl_sched_lock();
  event_put_isr(&down);
  event_put_isr(&up);
  pbl_sched_unlock();
#endif
}

static void prv_report_up(void) {
  /* Before the contact guard below: the gesture has to be closed on every path
   * that ends a contact, including the ones that never opened one upstream. */
  prv_close_contact();
  if (s_contact_active) {
    s_contact_active = false;
    if (s_measure_start_ticks != 0) {
      g_ft3168_contact_ms +=
          (uint32_t)(((pbl_uptime_ticks() - s_measure_start_ticks) * 1000) / PBL_TICK_HZ);
      s_measure_start_ticks = 0;
    }
    touch_handle_update(TouchState_FingerUp, s_contact_last.x, s_contact_last.y);
  }
}

static void prv_process_pending_messages(void *context) {
  g_ft3168_samples++;
  uint8_t status = 0;
  if (!prv_read_data(FT3168_TD_STATUS, &status, 1)) {
    PBL_LOG_WRN("FT3168 status read failed");
    prv_report_up();
    prv_rearm();
    return;
  }

  if ((status & 0x0F) == 0) {
    prv_report_up();
    prv_rearm();
    return;
  }

  uint8_t data[FT3168_TOUCH_DATA_SIZE] = {0};
  if (!prv_read_data(FT3168_TOUCH_DATA_REG, data, sizeof(data))) {
    PBL_LOG_WRN("FT3168 contact read failed");
    prv_report_up();
    prv_rearm();
    return;
  }

  const uint8_t event = (data[0] >> 6) & 0x3;
  GPoint point = {
    .x = (int16_t)(((uint16_t)(data[0] & 0x0F) << 8) | data[1]),
    .y = (int16_t)(((uint16_t)(data[2] & 0x0F) << 8) | data[3]),
  };

  /*
   * The panel's native coordinates are the panel's: 410x502. The framebuffer
   * is half that in each axis (see display_esp32c6.h), so a raw contact has to
   * be halved before anything above the driver sees it -- max_x/max_y are the
   * render geometry, not the glass.
   */
  point.x /= 2;
  point.y /= 2;

  if (FT3168->invert_x_axis) {
    point.x = FT3168->max_x - point.x;
  }
  if (FT3168->invert_y_axis) {
    point.y = FT3168->max_y - point.y;
  }

  point.x = PBL_CLAMP(point.x, 0, FT3168->max_x - 1);
  point.y = PBL_CLAMP(point.y, 0, FT3168->max_y - 1);

  s_contact_last = point;

  if (event != FT3168_EVENT_LIFT_UP && !s_gesture_active) {
    s_gesture_active = true;
    s_gesture_start = point;
    s_gesture_start_ticks = pbl_uptime_ticks();
#ifdef CONFIG_TOUCH_ONLY_INPUT
    /* Decided once, when the contact opens: stay quiet about buttons while the
     * foreground app owns touch itself or touch navigation is running, so one
     * finger does not both press a key and navigate. The wake and the gesture
     * report above are not gated -- those are wanted either way. */
    s_inject_allowed = touch_service_is_globally_enabled() && !touch_nav_enabled() &&
                       !touch_has_app_subscribers();
#endif
  }

  if (event == FT3168_EVENT_LIFT_UP) {
    prv_report_up();
  } else {
    if (!s_contact_active) {
      s_measure_start_ticks = pbl_uptime_ticks();
    }
    s_contact_active = true;
    touch_handle_update(TouchState_FingerDown, point.x, point.y);
  }

  prv_rearm();
}

static void prv_set_enabled(bool enabled);

static int prv_init(const struct pbl_touch *touch) {
  gpio_output_init(&FT3168->reset, GPIO_OType_PP);

  prv_hw_reset();

  uint8_t chip_id = 0;
  uint8_t fw_version = 0;
  uint8_t vendor_id = 0;
  if (!prv_read_data(FT3168_CHIP_ID, &chip_id, 1)) {
    PBL_LOG_ERR("Could not read FT3168 chip ID");
    return -ENODEV;
  }
  (void)prv_read_data(FT3168_FW_VERSION, &fw_version, 1);
  (void)prv_read_data(FT3168_VENDOR_ID, &vendor_id, 1);

  PBL_LOG_DBG("FT3168 chip 0x%02X vendor 0x%02X firmware 0x%02X",
              chip_id, vendor_id, fw_version);

  /* Snapshot the identity and mode registers for JTAG. ID_G_MODE (0xA4) is the
   * one that matters: this driver never writes it, and whether the chip pulses
   * INT per report or holds it down for the whole touch decides whether a
   * falling-edge EXTI sees one sample per gesture or many. */
  {
    uint8_t mode = 0, pwr = 0;
    const bool ok = prv_read_data(FT3168_ID_G_MODE, &mode, 1) &&
                    prv_read_data(FT3168_PWR_MODE, &pwr, 1);
    g_ft3168_regs[0] = chip_id;
    g_ft3168_regs[1] = mode;
    g_ft3168_regs[2] = pwr;
    g_ft3168_regs[3] = fw_version;
    g_ft3168_regs[4] = vendor_id;
    g_ft3168_regs[5] = ok ? 1u : 0u;
  }

  exti_configure_pin(FT3168->int_exti, ExtiTrigger_Falling, prv_exti_cb);

  prv_set_enabled(false);
  return 0;
}

static void prv_set_enabled(bool enabled) {
#ifdef CONFIG_TOUCH_ALWAYS_ON
  /* Where touch doubles as the button input it must stay powered. The service
   * layer disables it whenever no app subscribes to touch events, which would
   * take the buttons with it. */
  if (!enabled) {
    return;
  }
#endif

  if (enabled) {
    /* Drain whatever is pending so the chip releases INT before the line is
     * unmasked; otherwise the reset pulse's own report re-triggers the ISR
     * immediately. */
    uint8_t scratch[FT3168_TOUCH_DATA_SIZE] = {0};
    uint8_t status = 0;
    (void)prv_read_data(FT3168_TD_STATUS, &status, 1);
    (void)prv_read_data(FT3168_TOUCH_DATA_REG, scratch, sizeof(scratch));

    s_enabled = true;
    exti_enable(FT3168->int_exti);
  } else {
    s_enabled = false;
    exti_disable(FT3168->int_exti);
    prv_report_up();
    (void)prv_write_data(FT3168_PWR_MODE, FT3168_PWR_MODE_SLEEP);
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
PBL_TOUCH_STATE_DEFINE(pbl_touch_ft3168);
const struct pbl_touch pbl_touch_ft3168 =
    PBL_TOUCH_INIT(pbl_touch_ft3168, "touch", &esp32c6_panel_rails, &s_ops);
PBL_DEVICE_REGISTER(pbl_touch_ft3168, &pbl_touch_ft3168.dev);
