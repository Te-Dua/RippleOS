/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/* ESP32-C3 battery driver (ESP32-2424S012)
 *
 * The board has no battery sense path: every ADC-capable pin (GPIO0-4 on
 * ADC1, GPIO5 on ADC2) is taken by the display and touch controller, and
 * the C3 has no internal VBAT channel. The cell voltage itself therefore
 * cannot be measured, and any percentage above the warning region is a
 * nominal placeholder, not a reading.
 *
 * The 3.3V rail could be bracketed by sweeping the brownout comparator's
 * threshold over the analog REGI2C bus, and this driver used to do that. It
 * cost days of debugging: walking the trip point down from 3270mV parks the
 * comparator at the edge of a healthy 3.3V rail every 30 seconds, and the
 * board reset with a brownout cause at random intervals of minutes. Removing
 * it took the watch from dying every few minutes to running for hours. Do not
 * reintroduce it: above dropout the reading was a placeholder anyway.
 *
 * USB presence is derived from the USB Serial/JTAG start-of-frame counter,
 * which only advances while a host is driving the bus. Charging on this
 * board is handled autonomously by the charge IC whenever VBUS is present,
 * so "USB connected" is the best available proxy for "charging".
 */

#include <pbl/kernel/time.h>
#include <pbl/drivers/charger.h>
#include <pbl/drivers/charger/esp32.h>

#include <pbl/drivers/rtc.h>
#include <pbl/settings/settings.h>
#include <pbl/kernel/compiler.h>
#include <pbl/kernel/delay.h>
#include <pbl/logging/logging.h>


#include <stdbool.h>
#include <stdint.h>
#include <time.h>

/* USB Serial/JTAG frame counter — advances once per SOF (1 ms) while a
 * host is connected. Read-only, so sampling it disturbs nothing else. */
#define USJ_FRAM_NUM      (*(volatile uint32_t *)(0x60043000 + 0x24))
#define USJ_SOF_FRAME_IDX 0x7FFU

/* Sampling window. Must exceed one SOF interval by a healthy margin so a
 * connected host always moves the counter. */
#define SAMPLE_INTERVAL_MS 50U

/* What we report, always. Not a reading: the cell cannot be measured on this
 * board (see the note at the top of this file), and a level that cannot be
 * measured must not be displayed as if it had been. Sits near a full cell so
 * it never crosses the low-power threshold and never invents a warning. */
#define NOMINAL_MV 4200

static bool s_usb_connected;
static uint16_t s_last_frame;
static uint32_t s_last_sample_ms;

static uint32_t prv_now_ms(void) {
  return (uint32_t)pbl_uptime_ms();
}

static int prv_init(const struct pbl_charger *charger) {
  s_last_frame = (uint16_t)(USJ_FRAM_NUM & USJ_SOF_FRAME_IDX);
  s_last_sample_ms = prv_now_ms();
  s_usb_connected = false;
  return 0;
}

static bool prv_online(void) {
  uint32_t now = prv_now_ms();

  /* Hold the cached answer between windows so back-to-back callers see a
   * consistent value — battery_state.c queries charging and plugged state
   * in the same breath and must not get a torn result. */
  if ((uint32_t)(now - s_last_sample_ms) < SAMPLE_INTERVAL_MS) {
    return s_usb_connected;
  }

  uint16_t frame = (uint16_t)(USJ_FRAM_NUM & USJ_SOF_FRAME_IDX);

  /* The index wraps every 2048 ms, so a poll landing almost exactly on a
   * wrap boundary can read unchanged while connected. That costs one
   * spurious "unplugged" sample and corrects itself on the next window. */
  bool connected = (frame != s_last_frame);
  if (connected != s_usb_connected) {
    PBL_LOG_DBG("USB %s", connected ? "connected" : "disconnected");
  }
  s_usb_connected = connected;
  s_last_frame = frame;
  s_last_sample_ms = now;

  return s_usb_connected;
}

static bool prv_charging(void) {
  /* The charge IC runs without firmware involvement and exposes no status
   * line to the SoC, so VBUS presence is all we can report. This stays
   * true once the cell is full, unlike a real charge-status pin. */
  return prv_online();
}


/* ── Runtime model (recorded, not reported) ────────────────────────
 *
 * The cell cannot be measured (see the note at the top of this file), and the
 * ESP32-C3 has no internal supply channel to fall back on: SOC_ADC_CHANNEL_NUM
 * gives ADC1 five channels and ADC2 one, all of them external pins, and the
 * only other analog blocks are the temperature sensor and the brownout
 * comparator -- and that watches the regulated rail, which holds flat until
 * the regulator drops out.
 *
 * So this is an estimate, not a measurement: time spent running on battery
 * against how long a charge is expected to last. It is wrong in the ways you
 * would expect -- it cannot see a cell that starts part-charged, and a wall
 * charger supplies VBUS without ever sending a SOF, so charging from one looks
 * like discharging.
 *
 * What keeps it from being pure guesswork is that it learns: the expected
 * runtime is replaced by what the watch actually managed, the first time it
 * runs a charge down far enough to find out.
 */

#define BATTERY_MODEL_MAGIC 0xBA77E01u

/* Held across a warm reset so a reboot does not restore the watch to "full".
 * A power cycle does clear it, which is the honest answer anyway: the cell was
 * disconnected or flat. */
typedef struct {
  uint32_t magic;
  uint32_t discharge_s;     //!< seconds on battery since the last full charge
  uint32_t charge_s;        //!< seconds on the charger since it was plugged in
  uint32_t runtime_s;       //!< expected runtime on a full charge
  uint32_t saved_discharge_s;  //!< discharge_s at the last flash checkpoint
  uint64_t last_ticks;
  bool was_charging;
} BatteryModel;

static BatteryModel s_model PBL_SECTION(".noinit");

/* Starting guess, replaced by measurement once a discharge has been observed:
 * capacity over typical draw. 200mAh at ~100mA is about two hours. */
#define BATTERY_CAPACITY_MAH  200u
#define BATTERY_TYPICAL_MA    100u
#define BATTERY_DEFAULT_RUNTIME_S ((BATTERY_CAPACITY_MAH * 3600u) / BATTERY_TYPICAL_MA)

/* The charge IC runs at its own pace and tells us nothing, so assume a full
 * charge takes about an hour and call it full after that. */
#define BATTERY_CHARGE_FULL_S 3600u

static void prv_model_load(void);

static void prv_model_init_if_needed(void) {
  if (s_model.magic == BATTERY_MODEL_MAGIC) {
    return;
  }

  s_model = (BatteryModel) {
    .magic = BATTERY_MODEL_MAGIC,
    .runtime_s = BATTERY_DEFAULT_RUNTIME_S,
    .last_ticks = pbl_uptime_ticks(),
  };

  prv_model_load();
}

/* The learned runtime has to outlive a flat battery, and .noinit does not: the
 * power loss that ends a discharge is exactly the event worth learning from.
 * Keep it in a settings file, and checkpoint how far the current discharge got
 * so the next boot can see how long the watch really lasted. */
#define BATTERY_SETTINGS_FILE "/battmodel"
#define BATTERY_SETTINGS_MAX_SIZE 1024

static const char RUNTIME_KEY[] = "runtime_s";
static const char LAST_DISCHARGE_KEY[] = "last_dis_s";

static bool prv_settings_open(struct pbl_settings_file *file) {
  return pbl_settings_open(file, BATTERY_SETTINGS_FILE, BATTERY_SETTINGS_MAX_SIZE) == 0;
}

static void prv_model_load(void) {
  struct pbl_settings_file file;
  uint32_t runtime_s = 0;
  uint32_t last_discharge_s = 0;

  if (!prv_settings_open(&file)) {
    return;
  }

  pbl_settings_get(&file, RUNTIME_KEY, sizeof(RUNTIME_KEY), &runtime_s, sizeof(runtime_s));
  pbl_settings_get(&file, LAST_DISCHARGE_KEY, sizeof(LAST_DISCHARGE_KEY),
                    &last_discharge_s, sizeof(last_discharge_s));
  pbl_settings_close(&file);

  if (runtime_s > 0) {
    s_model.runtime_s = runtime_s;
  }

  /* The last session ran most of the expected runtime and then stopped without
   * telling us -- the cell went flat. That is the measurement. */
  if (last_discharge_s > (s_model.runtime_s / 2u)) {
    s_model.runtime_s = last_discharge_s;
  }
}

static void prv_model_save(void) {
  struct pbl_settings_file file;

  if (!prv_settings_open(&file)) {
    return;
  }

  pbl_settings_set(&file, RUNTIME_KEY, sizeof(RUNTIME_KEY),
                    &s_model.runtime_s, sizeof(s_model.runtime_s));
  pbl_settings_set(&file, LAST_DISCHARGE_KEY, sizeof(LAST_DISCHARGE_KEY),
                    &s_model.discharge_s, sizeof(s_model.discharge_s));
  pbl_settings_close(&file);
}

static void prv_model_update(bool charging) {
  const uint64_t now = pbl_uptime_ticks();
  uint32_t elapsed_s = 0;

  prv_model_init_if_needed();

  /* Ticks restart at boot, so a step backwards means we rebooted rather than
   * that time passed. */
  if (now > s_model.last_ticks) {
    elapsed_s = (uint32_t)((now - s_model.last_ticks) / PBL_TICK_HZ);
  }
  if (elapsed_s == 0) {
    return;
  }
  s_model.last_ticks = now;

  if (charging) {
    if (!s_model.was_charging) {
      s_model.charge_s = 0;
    }
    s_model.charge_s += elapsed_s;

    if (s_model.charge_s >= BATTERY_CHARGE_FULL_S) {
      if (s_model.discharge_s != 0) {
        s_model.discharge_s = 0;
        prv_model_save();
      }
    } else {
      /* Walk the discharge back in proportion to how far through a charge we
       * are, so the reported level climbs rather than jumping at the end. */
      const uint32_t recovered = (BATTERY_DEFAULT_RUNTIME_S * elapsed_s) / BATTERY_CHARGE_FULL_S;
      s_model.discharge_s = (s_model.discharge_s > recovered) ? (s_model.discharge_s - recovered) : 0;
    }
  } else {
    if (s_model.was_charging) {
      s_model.charge_s = 0;
    }
    s_model.discharge_s += elapsed_s;

    /* Ran longer than expected: the estimate was pessimistic, so raise it.
     * This is the self-calibration -- after a deep discharge the runtime is
     * what this watch and this cell actually managed, not a guess. */
    if (s_model.discharge_s > s_model.runtime_s) {
      s_model.runtime_s = s_model.discharge_s;
    }

    /* Checkpoint every few percent rather than every sample: enough to know
     * how far a discharge got if power is lost, without writing flash
     * constantly. */
    { const uint32_t step = (s_model.runtime_s / 20u) + 1u;
      if ((s_model.discharge_s - s_model.saved_discharge_s) >= step) {
        s_model.saved_discharge_s = s_model.discharge_s;
        prv_model_save();
      }
    }
  }

  s_model.was_charging = charging;
}

static int prv_millivolts(void) {
  const bool charging = prv_online();

  /* Keep the model running even though it no longer drives the reported
   * level: it checkpoints how long this watch actually lasts on a charge to
   * flash, and surviving a flat cell is the only way that number is ever
   * learned. Reporting it was the mistake, not measuring it. */
  prv_model_update(charging);

  return NOMINAL_MV;
}

/* ── Charger class ────────────────────────────────────────────────── */

static int prv_is_online(const struct pbl_charger *charger, bool *online) {
  *online = prv_online();
  return 0;
}

static int prv_get_status(const struct pbl_charger *charger, enum pbl_charger_status *status) {
  *status = prv_charging() ? PBL_CHARGER_STATUS_CONSTANT_CURRENT : PBL_CHARGER_STATUS_UNKNOWN;
  return 0;
}

static int prv_get_measurements(const struct pbl_charger *charger,
                                struct pbl_charger_measurements *meas) {
  *meas = (struct pbl_charger_measurements){
    .voltage_mv = prv_millivolts(),
    .temp_mc = 25000,
  };
  return 0;
}

/* Charging is autonomous: no charge-enable line is wired to the SoC. */
static int prv_enable(const struct pbl_charger *charger, bool enable) {
  return 0;
}

const struct pbl_charger_ops pbl_charger_esp32c3_ops = {
  .init = prv_init,
  .is_online = prv_is_online,
  .get_status = prv_get_status,
  .get_measurements = prv_get_measurements,
  .enable = prv_enable,
};
