/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>
#include <inttypes.h>

#include <pbl/drivers/accel.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/imu/qmi8658/qmi8658.h>
#include <pbl/kernel/time.h>
#include <pbl/drivers/rtc.h>
#include <pbl/kernel/delay.h>
#include <pbl/logging/logging.h>
#include <pbl/services/imu/units.h>
#include <pbl/kernel/work.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

PBL_LOG_MODULE_DEFINE(driver_accel_qmi8658, CONFIG_DRIVER_IMU_LOG_LEVEL);

// The single instance, for timer context
static const struct pbl_qmi8658 *s_dev;

// Implementation notes:
//
// - Gyroscope is unused; only the accelerometer is enabled. Accelerometer-only
//   ODRs are 31.25 Hz and up (below that are low-power modes with coarser
//   rates), so 25 Hz subscribers get 31.25 Hz and the accel service decimates.
// - The FIFO is collected from a repeating timer, not the INT pins: the cadence
//   is the same, and nothing depends on which pin the FIFO watermark is routed
//   to. With INT1 wired, the any-motion engine raises it while the watch
//   moves, and the gesture detectors read the FIFO quickly only from then
//   until it is still again; otherwise the subscribers' cadence holds, or no
//   timer at all. Wake-on-motion mode is not used: it takes no samples.
// - The I2C controller reads at most 32 bytes per transfer, so the FIFO is read
//   in chunks. Reads of FIFO_DATA do not advance the register address, so each
//   chunk continues where the last stopped.

// Time the part may NACK after a soft reset, and the bound on waiting for it
#define QMI8658_RESET_NACK_US    2000U
#define QMI8658_RESET_TIMEOUT_US 500000U
#define QMI8658_RESET_POLL_US    1000U

// Bound on polls of STATUSINT for a CTRL9 command handshake
#define QMI8658_CTRL9_POLLS 100U

// DRDY polling for single-shot peeks
#define QMI8658_DRDY_POLL_DELAY_MS   5
#define QMI8658_DRDY_POLL_TIMEOUT_MS 100

// Largest FIFO read the I2C controller takes in one transfer: five samples
#define QMI8658_FIFO_CHUNK_BYTES (5U * QMI8658_SAMPLE_SIZE_BYTES)

// Batches are collected before the FIFO is three quarters full
#define QMI8658_POLL_MAX_SAMPLES ((QMI8658_FIFO_SAMPLES * 3U) / 4U)

// Scale range for 16-bit two's complement samples
#define QMI8658_S16_SCALE_RANGE 32768

// Registers
#define QMI8658_WHO_AM_I      0x00U
#define QMI8658_CTRL1         0x02U
#define QMI8658_CTRL2         0x03U
#define QMI8658_CTRL7         0x08U
#define QMI8658_CTRL8         0x09U
#define QMI8658_CTRL9         0x0AU
#define QMI8658_CAL1_L        0x0BU
#define QMI8658_CAL1_H        0x0CU
#define QMI8658_CAL2_L        0x0DU
#define QMI8658_CAL2_H        0x0EU
#define QMI8658_CAL3_L        0x0FU
#define QMI8658_CAL3_H        0x10U
#define QMI8658_CAL4_L        0x11U
#define QMI8658_CAL4_H        0x12U
#define QMI8658_FIFO_WTM_TH   0x13U
#define QMI8658_FIFO_CTRL     0x14U
#define QMI8658_FIFO_SMPL_CNT 0x15U
#define QMI8658_FIFO_DATA     0x17U
#define QMI8658_STATUSINT     0x2DU
#define QMI8658_STATUS0       0x2EU
#define QMI8658_STATUS1       0x2FU
#define QMI8658_AX_L          0x35U
#define QMI8658_RST_RESULT    0x4DU
#define QMI8658_RESET         0x60U

// WHO_AM_I value
#define QMI8658_WHO_AM_I_VAL 0x05U

// RESET command and RST_RESULT done flag
#define QMI8658_RESET_CMD       0xB0U
#define QMI8658_RST_RESULT_DONE 0x80U

// CTRL1 fields: register auto-increment; little-endian is the reset default
#define QMI8658_CTRL1_ADDR_AI 0x40U
#define QMI8658_CTRL1_INT1_EN 0x08U

// CTRL2 fields
#define QMI8658_CTRL2_FS_SHIFT 4U
#define QMI8658_CTRL2_FS_2G    0x0U
#define QMI8658_CTRL2_FS_4G    0x1U
#define QMI8658_CTRL2_FS_8G    0x2U
#define QMI8658_CTRL2_FS_16G   0x3U
#define QMI8658_ODR_250HZ      0x5U
#define QMI8658_ODR_125HZ      0x6U
#define QMI8658_ODR_62HZ5      0x7U
#define QMI8658_ODR_31HZ25     0x8U

// CTRL7 fields
#define QMI8658_CTRL7_AEN 0x01U

// CTRL9 commands
#define QMI8658_CMD_ACK      0x00U
#define QMI8658_CMD_RST_FIFO 0x04U
#define QMI8658_CMD_REQ_FIFO 0x05U
#define QMI8658_CMD_MOTION   0x0EU

// CTRL8 fields: CTRL9 handshake on STATUSINT rather than INT1, which would
// otherwise pulse on every command; motion events on INT1; Any-Motion engine
#define QMI8658_CTRL8_HANDSHAKE_STATUSINT 0x80U
#define QMI8658_CTRL8_MOTION_INT1         0x40U
#define QMI8658_CTRL8_ANY_MOTION_EN       0x02U

// STATUS1 fields
#define QMI8658_STATUS1_ANY_MOTION 0x20U

// Motion engine parameters, passed in two CTRL9 calls told apart by CAL4_H.
// MOTION_MODE_CTRL in CAL4_L: Any-Motion on X, Y or Z.
#define QMI8658_MOTION_SET1    0x01U
#define QMI8658_MOTION_SET2    0x02U
#define QMI8658_ANY_MOTION_XYZ 0x07U

// STATUSINT fields
#define QMI8658_STATUSINT_CMD_DONE 0x80U

// STATUS0 fields
#define QMI8658_STATUS0_ADA 0x01U

// FIFO_CTRL fields: 128-sample FIFO in stream mode
#define QMI8658_FIFO_CTRL_BYPASS     0x00U
#define QMI8658_FIFO_CTRL_STREAM_128 ((0x3U << 2) | 0x2U)

// FIFO_STATUS fields; the low two bits are the high bits of the count
#define QMI8658_FIFO_STATUS_CNT_HI   0x03U
#define QMI8658_FIFO_STATUS_OVERFLOW 0x20U

////////////////////////////////////////////////////////////////////////////////
// Private
////////////////////////////////////////////////////////////////////////////////

static bool prv_write(uint8_t reg, uint8_t val) {
  const bool ret = pbl_i2c_reg_write_byte(&s_dev->i2c, reg, val) == 0;
  return ret;
}

static bool prv_read(uint8_t reg, uint8_t *data, uint16_t len) {
  const bool ret = pbl_i2c_burst_read(&s_dev->i2c, reg, data, len) == 0;
  return ret;
}

//! Run a CTRL9 command: issue it, wait for it to complete, acknowledge it.
static bool prv_ctrl9(uint8_t cmd) {
  uint8_t status = 0U;

  if (!prv_write(QMI8658_CTRL9, cmd)) {
    return false;
  }
  for (uint32_t i = 0; i < QMI8658_CTRL9_POLLS; i++) {
    if (prv_read(QMI8658_STATUSINT, &status, 1) && (status & QMI8658_STATUSINT_CMD_DONE)) {
      break;
    }
  }
  if (!(status & QMI8658_STATUSINT_CMD_DONE)) {
    PBL_LOG_ERR("CTRL9 command 0x%02x did not complete", cmd);
  }
  if (!prv_write(QMI8658_CTRL9, QMI8658_CMD_ACK)) {
    return false;
  }
  for (uint32_t i = 0; i < QMI8658_CTRL9_POLLS; i++) {
    if (prv_read(QMI8658_STATUSINT, &status, 1) && !(status & QMI8658_STATUSINT_CMD_DONE)) {
      return true;
    }
  }
  return false;
}

static uint8_t prv_fs_bits(void) {
  uint8_t fs;
  switch (CONFIG_ACCEL_QMI8658_SCALE_MG) {
    case 2000:
      fs = QMI8658_CTRL2_FS_2G;
      break;
    case 8000:
      fs = QMI8658_CTRL2_FS_8G;
      break;
    case 16000:
      fs = QMI8658_CTRL2_FS_16G;
      break;
    default:
      fs = QMI8658_CTRL2_FS_4G;
      break;
  }
  return (uint8_t)(fs << QMI8658_CTRL2_FS_SHIFT);
}

static int16_t prv_axis_raw_mg(IMUCoordinateAxis axis, const uint8_t *raw) {
  const uint8_t *p = &raw[s_dev->axis_map[axis] * 2U];
  const int16_t counts = (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8U));
  int16_t val = (int16_t)(s_dev->axis_dir[axis] * ((int32_t)counts * CONFIG_ACCEL_QMI8658_SCALE_MG /
                                                   QMI8658_S16_SCALE_RANGE));
  if (s_dev->state->rotated && (axis == AXIS_X || axis == AXIS_Y)) {
    val = (int16_t)-val;
  }
  return val;
}

static void prv_raw_to_mg(const uint8_t *raw, struct pbl_accel_sample *sample) {
  sample->x = prv_axis_raw_mg(AXIS_X, raw);
  sample->y = prv_axis_raw_mg(AXIS_Y, raw);
  sample->z = prv_axis_raw_mg(AXIS_Z, raw);
}

static uint64_t prv_get_curr_system_time_us(void) {
  return pbl_realtime_ms() * 1000ULL;
}

/*
 * Shakes and raises, detected in software on the samples read from the FIFO: the part's own
 * motion engines would need registers no reference here documents. While either is wanted the
 * accelerometer keeps sampling, and the FIFO is read often enough to answer within a fraction
 * of a second.
 */
#define GESTURE_INTERVAL_US 32000U
#define GESTURE_POLL_MS     160U
#define GESTURE_FIFO_WTM    16U

//! Shake: a change between two samples, on any axis, of at least the threshold.
#define SHAKE_THRESHOLD_MAX_MG  2400
#define SHAKE_THRESHOLD_MIN_MG  1000
#define SHAKE_THRESHOLD_HIGH_MG 450
#define SHAKE_QUIET_MS          1000U

//! Raise: the face turned up toward the wearer and held there, shortly after it faced away with
//! the forearm tilted. X runs along the forearm, so turning the wrist alone leaves it level and
//! is not a raise.
#define RAISE_FACE_UP_Z_MG   (-500)
#define RAISE_FACE_AWAY_Z_MG (-400)
#define RAISE_ARM_DOWN_X_MG  300
#define RAISE_STEADY_MG      200
#define RAISE_STEADY_SAMPLES 6U
#define RAISE_WINDOW_MS      2000U

//! Any-Motion: a change between two samples, in 1/32 g, for this many samples in a row. Low
//! enough for the start of a slow raise. The FIFO is read quickly until this long after it.
#define ANY_MOTION_THRESHOLD 2U
#define ANY_MOTION_SAMPLES   1U
#define MOVING_MS            3000U
//! Samples dropped after the accelerometer is enabled: the first two read full scale.
#define SETTLE_SAMPLES 3U

static void prv_report_gesture(enum pbl_accel_event_type type, IMUCoordinateAxis axis,
                               int32_t direction) {
  pbl_accel_report_event(&s_dev->accel, &(const struct pbl_accel_event){
                                          .type = type,
                                          .axis = axis,
                                          .direction = direction,
                                        });
}

static void prv_detect_gestures(const uint8_t *buf, uint16_t num_samples) {
  QMI8658State *state = s_dev->state;
  const uint64_t now = pbl_uptime_ticks();

  for (uint16_t i = 0U; i < num_samples; i++) {
    if (state->settle_samples > 0U) {
      state->settle_samples--;
      continue;
    }
    const uint8_t *raw = &buf[i * QMI8658_SAMPLE_SIZE_BYTES];
    const int16_t mg[3] = {
      prv_axis_raw_mg(AXIS_X, raw), prv_axis_raw_mg(AXIS_Y, raw), prv_axis_raw_mg(AXIS_Z, raw)
    };

    int32_t delta_max = 0;
    IMUCoordinateAxis delta_axis = AXIS_X;
    int32_t delta_dir = 1;
    if (state->have_last) {
      for (int a = 0; a < 3; a++) {
        const int32_t d = (int32_t)mg[a] - state->last_mg[a];
        if (PBL_ABS(d) > delta_max) {
          delta_max = PBL_ABS(d);
          delta_axis = (IMUCoordinateAxis)a;
          delta_dir = (d >= 0) ? 1 : -1;
        }
      }
    }
    memcpy(state->last_mg, mg, sizeof(mg));
    const bool had_last = state->have_last;
    state->have_last = true;

    if (had_last && delta_max >= state->shake_threshold_mg && now >= state->shake_quiet_until) {
      state->shake_quiet_until = now + pbl_ms_to_ticks(SHAKE_QUIET_MS);
      prv_report_gesture(PBL_ACCEL_EVENT_SHAKE, delta_axis, delta_dir);
    }

    if (mg[AXIS_Z] > RAISE_FACE_AWAY_Z_MG) {
      state->face_up_count = 0U;
      state->raised = false;
      if (PBL_ABS(mg[AXIS_X]) > RAISE_ARM_DOWN_X_MG) {
        state->face_away_ticks = now;
      }
    } else if (mg[AXIS_Z] < RAISE_FACE_UP_Z_MG && had_last && delta_max < RAISE_STEADY_MG) {
      if (state->face_up_count < UINT8_MAX) {
        state->face_up_count++;
      }
    } else {
      state->face_up_count = 0U;
    }

    if (!state->raised && state->face_up_count >= RAISE_STEADY_SAMPLES &&
        now - state->face_away_ticks <= pbl_ms_to_ticks(RAISE_WINDOW_MS)) {
      state->raised = true;
      prv_report_gesture(PBL_ACCEL_EVENT_RAISE, AXIS_Z, -1);
    }
  }
}

static void prv_report_samples(uint16_t num_samples) {
  const int8_t rotate = s_dev->state->rotated ? -1 : 1;
  const uint32_t interval_us = s_dev->state->sampling_interval_us;
  // The newest sample was taken about now; the rest came before it.
  const uint64_t now_us = prv_get_curr_system_time_us();
  AccelRawBatch batch = {
    .data = s_dev->state->raw_sample_buf,
    .num_samples = num_samples,
    .stride = QMI8658_SAMPLE_SIZE_BYTES,
    .axis =
        {
          [AXIS_X] =
              {.offset = s_dev->axis_map[AXIS_X] * 2U,
               .sign = (int8_t)(s_dev->axis_dir[AXIS_X] * rotate)},
          [AXIS_Y] =
              {.offset = s_dev->axis_map[AXIS_Y] * 2U,
               .sign = (int8_t)(s_dev->axis_dir[AXIS_Y] * rotate)},
          [AXIS_Z] = {.offset = s_dev->axis_map[AXIS_Z] * 2U, .sign = s_dev->axis_dir[AXIS_Z]},
        },
    .scale_num = CONFIG_ACCEL_QMI8658_SCALE_MG,
    .scale_den = QMI8658_S16_SCALE_RANGE,
    .first_timestamp_us = now_us - (uint64_t)(num_samples - 1U) * interval_us,
    .sampling_interval_us = interval_us,
  };

  s_dev->state->num_batches++;
  pbl_accel_report_samples(&s_dev->accel, &batch);
}

//! Read whatever the FIFO holds and hand it to the listener.
static void prv_collect_fifo(void) {
  uint8_t cnt[2];

  if (!prv_read(QMI8658_FIFO_SMPL_CNT, cnt, sizeof(cnt))) {
    PBL_LOG_ERR("Could not read FIFO count");
    return;
  }

  // The count is in 16-bit words
  const uint32_t bytes = 2U * ((((uint32_t)cnt[1] & QMI8658_FIFO_STATUS_CNT_HI) << 8U) | cnt[0]);
  const uint16_t samples = (uint16_t)PBL_MIN(bytes / QMI8658_SAMPLE_SIZE_BYTES, QMI8658_FIFO_SAMPLES);
  if (cnt[1] & QMI8658_FIFO_STATUS_OVERFLOW) {
    s_dev->state->num_overflows++;
    // The oldest samples are gone, so the first one left follows a gap
    s_dev->state->have_last = false;
    // Waiting for motion, the FIFO is left to overflow and keeps the newest
    if (s_dev->state->num_samples > 0U) {
      PBL_LOG_WRN("FIFO overflowed");
    }
  }
  if (samples == 0U) {
    return;
  }

  if (!prv_ctrl9(QMI8658_CMD_REQ_FIFO)) {
    PBL_LOG_ERR("Could not request FIFO read");
    return;
  }

  const uint32_t total = (uint32_t)samples * QMI8658_SAMPLE_SIZE_BYTES;
  bool ok = true;
  for (uint32_t off = 0; ok && off < total; off += QMI8658_FIFO_CHUNK_BYTES) {
    ok = prv_read(QMI8658_FIFO_DATA, &s_dev->state->raw_sample_buf[off],
                  (uint16_t)PBL_MIN(QMI8658_FIFO_CHUNK_BYTES, total - off));
  }

  // Writing FIFO_CTRL ends the read and lets the FIFO fill again
  if (!prv_write(QMI8658_FIFO_CTRL, QMI8658_FIFO_CTRL_STREAM_128)) {
    PBL_LOG_ERR("Could not write FIFO_CTRL");
  }

  if (!ok) {
    PBL_LOG_ERR("Could not read FIFO data");
    return;
  }

  if (s_dev->state->gestures) {
    prv_detect_gestures(s_dev->state->raw_sample_buf, samples);
  }
  if (s_dev->state->num_samples > 0U) {
    prv_report_samples(samples);
  }
}

//! Whether the FIFO is filled and read: for subscribers or for the gesture detectors.
static bool prv_streaming(void) {
  return s_dev->state->num_samples > 0U || s_dev->state->gestures;
}

//! Whether the gesture detectors want the FIFO read quickly: always, unless the any-motion
//! interrupt can say the watch is still.
static bool prv_moving(void) {
  const QMI8658State *state = s_dev->state;
  return state->gestures && (!state->motion_int || pbl_uptime_ticks() < state->moving_until);
}

//! How often the FIFO is read, in ms, or 0 to wait for motion.
static uint32_t prv_poll_period_ms(void) {
  const QMI8658State *state = s_dev->state;
  uint32_t period_ms = 0U;

  if (state->num_samples > 0U) {
    const uint32_t batch = PBL_MIN(state->num_samples, QMI8658_POLL_MAX_SAMPLES);
    period_ms = PBL_MAX((batch * state->sampling_interval_us) / 1000U, 1U);
  }
  if (prv_moving()) {
    period_ms = period_ms != 0U ? PBL_MIN(period_ms, GESTURE_POLL_MS) : GESTURE_POLL_MS;
  }
  return period_ms;
}

//! INT1 changed: the watch started or stopped moving. The pin stays masked until the next
//! read re-arms it.
static void prv_motion_isr(void) {
  QMI8658State *state = s_dev->state;

  if (!state->gestures) {
    return;
  }
  state->num_motion_ints++;
  const uint64_t now = pbl_uptime_ticks();
  const bool was_moving = now < state->moving_until;
  state->moving_until = now + pbl_ms_to_ticks(MOVING_MS);
  if (!was_moving) {
    pbl_delayed_work_reschedule(&pbl_sys_workq_high, &state->poll_work, PBL_NO_WAIT);
  }
}

static void prv_poll_work(struct pbl_work *work) {
  QMI8658State *state = s_dev->state;

  pbl_accel_lock(&s_dev->accel);
  if (prv_streaming() && state->sampling_interval_us != 0U) {
    prv_collect_fifo();
    if (state->motion_int) {
      // Still moving: the pin stays high and has no edge to report it
      uint8_t status;
      if (prv_moving() && prv_read(QMI8658_STATUS1, &status, 1) &&
          (status & QMI8658_STATUS1_ANY_MOTION)) {
        state->moving_until = pbl_uptime_ticks() + pbl_ms_to_ticks(MOVING_MS);
      }
      exti_enable(*s_dev->int1);
    }
    const uint32_t period_ms = prv_poll_period_ms();
    if (period_ms != 0U) {
      pbl_delayed_work_schedule_next(&state->poll_work, pbl_ms_to_ticks(period_ms));
    }
  }
  pbl_accel_unlock(&s_dev->accel);
}

static void prv_update_poll_timer(void) {
  QMI8658State *state = s_dev->state;

  if (!prv_streaming() || state->sampling_interval_us == 0U) {
    pbl_delayed_work_cancel(&state->poll_work);
    return;
  }
  if (state->motion_int) {
    exti_enable(*s_dev->int1);
  }
  const uint32_t period_ms = prv_poll_period_ms();
  if (period_ms != 0U) {
    pbl_delayed_work_reschedule(&pbl_sys_workq_high, &state->poll_work, PBL_MSEC(period_ms));
  } else {
    pbl_delayed_work_cancel(&state->poll_work);
  }
}

static bool prv_set_accel_enabled(bool on) {
  if (on) {
    s_dev->state->settle_samples = SETTLE_SAMPLES;
  }
  return prv_write(QMI8658_CTRL7, on ? QMI8658_CTRL7_AEN : 0U);
}

//! Sets up the Any-Motion engine to drive INT1. Called with the accelerometer off.
static bool prv_configure_any_motion(void) {
  return prv_write(QMI8658_CAL1_L, ANY_MOTION_THRESHOLD) &&
         prv_write(QMI8658_CAL1_H, ANY_MOTION_THRESHOLD) &&
         prv_write(QMI8658_CAL2_L, ANY_MOTION_THRESHOLD) && prv_write(QMI8658_CAL2_H, 0U) &&
         prv_write(QMI8658_CAL3_L, 0U) && prv_write(QMI8658_CAL3_H, 0U) &&
         prv_write(QMI8658_CAL4_L, QMI8658_ANY_MOTION_XYZ) &&
         prv_write(QMI8658_CAL4_H, QMI8658_MOTION_SET1) && prv_ctrl9(QMI8658_CMD_MOTION) &&
         prv_write(QMI8658_CAL1_L, ANY_MOTION_SAMPLES) && prv_write(QMI8658_CAL1_H, 0U) &&
         prv_write(QMI8658_CAL2_L, 0U) && prv_write(QMI8658_CAL2_H, 0U) &&
         prv_write(QMI8658_CAL3_L, 0U) && prv_write(QMI8658_CAL3_H, 0U) &&
         prv_write(QMI8658_CAL4_H, QMI8658_MOTION_SET2) && prv_ctrl9(QMI8658_CMD_MOTION) &&
         prv_write(QMI8658_CTRL8, QMI8658_CTRL8_HANDSHAKE_STATUSINT | QMI8658_CTRL8_MOTION_INT1 |
                                      QMI8658_CTRL8_ANY_MOTION_EN) &&
         prv_write(QMI8658_CTRL1, QMI8658_CTRL1_ADDR_AI | QMI8658_CTRL1_INT1_EN);
}

static bool prv_configure_odr(uint32_t interval_us) {
  uint8_t odr;

  if (interval_us == 0U) {
    s_dev->state->sampling_interval_us = 0U;
    return prv_set_accel_enabled(false);
  }
  if (interval_us >= 32000U) {
    odr = QMI8658_ODR_31HZ25;
    interval_us = 32000U;
  } else if (interval_us >= 16000U) {
    odr = QMI8658_ODR_62HZ5;
    interval_us = 16000U;
  } else if (interval_us >= 8000U) {
    odr = QMI8658_ODR_125HZ;
    interval_us = 8000U;
  } else {
    odr = QMI8658_ODR_250HZ;
    interval_us = 4000U;
  }

  if (!prv_write(QMI8658_CTRL2, prv_fs_bits() | odr) || !prv_set_accel_enabled(true)) {
    return false;
  }
  s_dev->state->sampling_interval_us = interval_us;
  return true;
}

static bool prv_configure_fifo(uint16_t num_samples) {
  // The FIFO is reconfigured with the accelerometer off
  if (!prv_set_accel_enabled(false)) {
    return false;
  }
  if (num_samples == 0U) {
    if (!prv_write(QMI8658_FIFO_CTRL, QMI8658_FIFO_CTRL_BYPASS)) {
      return false;
    }
  } else {
    if (!prv_ctrl9(QMI8658_CMD_RST_FIFO) ||
        !prv_write(QMI8658_FIFO_WTM_TH, (uint8_t)PBL_MIN(num_samples, QMI8658_FIFO_SAMPLES)) ||
        !prv_write(QMI8658_FIFO_CTRL, QMI8658_FIFO_CTRL_STREAM_128)) {
      return false;
    }
  }
  return prv_set_accel_enabled(s_dev->state->sampling_interval_us != 0U);
}

////////////////////////////////////////////////////////////////////////////////
// Accelerometer interface
////////////////////////////////////////////////////////////////////////////////

static int prv_set_shake_sensitivity_percent(const struct pbl_accel *accel, uint8_t percent);

static int prv_init(const struct pbl_accel *accel) {
  uint8_t val = 0U;

  s_dev = PBL_CONTAINER_OF(accel, const struct pbl_qmi8658, accel);

  if (!prv_read(QMI8658_WHO_AM_I, &val, 1)) {
    PBL_LOG_ERR("Could not read WHO_AM_I register");
    return -ENODEV;
  }
  if (val != QMI8658_WHO_AM_I_VAL) {
    PBL_LOG_ERR("Unexpected id: 0x%02X!=0x%02X", val, QMI8658_WHO_AM_I_VAL);
    return -ENODEV;
  }

  // Soft reset, so the defaults can be relied on. The part NACKs for a while.
  (void)prv_write(QMI8658_RESET, QMI8658_RESET_CMD);
  pbl_busy_wait_us(QMI8658_RESET_NACK_US);
  bool reset_done = false;
  for (uint32_t t = 0; t < QMI8658_RESET_TIMEOUT_US; t += QMI8658_RESET_POLL_US) {
    if (prv_read(QMI8658_RST_RESULT, &val, 1) && (val & QMI8658_RST_RESULT_DONE)) {
      reset_done = true;
      break;
    }
    pbl_busy_wait_us(QMI8658_RESET_POLL_US);
  }
  if (!reset_done) {
    PBL_LOG_ERR("Reset did not complete");
    return -EIO;
  }

  // Register auto-increment for burst reads; sensors off until sampling starts
  if (!prv_write(QMI8658_CTRL1, QMI8658_CTRL1_ADDR_AI) ||
      !prv_write(QMI8658_CTRL2, prv_fs_bits() | QMI8658_ODR_31HZ25) ||
      !prv_set_accel_enabled(false) || !prv_write(QMI8658_FIFO_CTRL, QMI8658_FIFO_CTRL_BYPASS)) {
    PBL_LOG_ERR("Could not configure");
    return -EIO;
  }

  pbl_delayed_work_init(&s_dev->state->poll_work, prv_poll_work);
  if (s_dev->int1 != nullptr) {
    // The handshake moves off INT1 before any command
    if (prv_write(QMI8658_CTRL8, QMI8658_CTRL8_HANDSHAKE_STATUSINT) && prv_configure_any_motion()) {
      s_dev->state->motion_int = true;
      exti_configure_pin(*s_dev->int1, ExtiTrigger_RisingFalling, prv_motion_isr);
    } else {
      PBL_LOG_ERR("Could not set up any-motion; gestures poll instead");
    }
  }
  (void)prv_set_shake_sensitivity_percent(accel, CONFIG_SERVICE_ACCEL_MANAGER_DEFAULT_SENSITIVITY);
  s_dev->state->raised = true;

  return 0;
}

//! The rate the part runs at: the subscribers', or the gesture rate when only those need it.
static uint32_t prv_effective_interval_us(void) {
  const QMI8658State *state = s_dev->state;
  if (state->req_interval_us != 0U) {
    return state->req_interval_us;
  }
  return state->gestures ? GESTURE_INTERVAL_US : 0U;
}

//! FIFO watermark: the subscribers' batch, or the gesture one when only those need it.
static uint16_t prv_effective_fifo_samples(void) {
  const QMI8658State *state = s_dev->state;
  if (state->num_samples != 0U) {
    return state->num_samples;
  }
  return state->gestures ? GESTURE_FIFO_WTM : 0U;
}

static int prv_set_sampling_interval(const struct pbl_accel *accel, uint32_t interval_us,
                                     uint32_t *actual_us) {
  s_dev->state->req_interval_us = interval_us;
  if (!prv_configure_odr(prv_effective_interval_us())) {
    PBL_LOG_ERR("Could not configure ODR");
    return -EIO;
  }
  prv_update_poll_timer();

  PBL_LOG_DBG("Set sampling interval to %" PRIu32 " us", s_dev->state->sampling_interval_us);

  if (actual_us) {
    *actual_us = s_dev->state->sampling_interval_us;
  }
  return 0;
}

static uint32_t prv_get_sampling_interval(const struct pbl_accel *accel) {
  return s_dev->state->sampling_interval_us;
}

static uint32_t prv_get_max_num_samples(const struct pbl_accel *accel) {
  return QMI8658_POLL_MAX_SAMPLES;
}

static int prv_set_num_samples(const struct pbl_accel *accel, uint32_t num_samples) {
  num_samples = PBL_MIN(num_samples, QMI8658_POLL_MAX_SAMPLES);

  // Salvage what is queued before the FIFO is reset
  if (prv_streaming()) {
    prv_collect_fifo();
  }

  s_dev->state->num_samples = (uint16_t)num_samples;
  if (!prv_configure_fifo(prv_effective_fifo_samples())) {
    PBL_LOG_ERR("Could not configure FIFO");
    return -EIO;
  }
  prv_update_poll_timer();

  PBL_LOG_DBG("Set number of samples to %" PRIu32, num_samples);

  return 0;
}

//! True once a sample is ready, or when the status read fails.
static bool prv_data_ready(bool *read_ok) {
  uint8_t status = 0U;
  *read_ok = prv_read(QMI8658_STATUS0, &status, 1);
  return !*read_ok || (status & QMI8658_STATUS0_ADA) != 0U;
}

static int prv_peek(const struct pbl_accel *accel, struct pbl_accel_sample *data) {
  uint8_t raw[QMI8658_SAMPLE_SIZE_BYTES];
  const bool sampling = s_dev->state->sampling_interval_us != 0U;
  int err = 0;

  // The output registers update at the ODR whether or not the FIFO is in use
  if (!sampling) {
    if (!prv_set_accel_enabled(true)) {
      return -EIO;
    }
    bool read_ok;
    const int rc = PBL_POLL_SLEEP_MS(prv_data_ready(&read_ok), QMI8658_DRDY_POLL_DELAY_MS,
                                     QMI8658_DRDY_POLL_TIMEOUT_MS);
    if (!read_ok || rc < 0) {
      PBL_LOG_ERR("No sample within %d ms", QMI8658_DRDY_POLL_TIMEOUT_MS);
      err = -EIO;
      goto end;
    }
  }

  if (!prv_read(QMI8658_AX_L, raw, sizeof(raw))) {
    PBL_LOG_ERR("Failed to read sample");
    err = -EIO;
    goto end;
  }
  prv_raw_to_mg(raw, data);
  data->timestamp_us = prv_get_curr_system_time_us();

end:
  if (!sampling) {
    (void)prv_set_accel_enabled(false);
  }
  return err;
}

static int prv_set_rotated(const struct pbl_accel *accel, bool rotated) {
  s_dev->state->rotated = rotated;
  return 0;
}

static int prv_set_shake_detection(const struct pbl_accel *accel, bool on) {
  QMI8658State *state = s_dev->state;
  if (state->gestures == on) {
    return 0;
  }
  if (prv_streaming()) {
    prv_collect_fifo();
  }
  state->gestures = on;
  state->have_last = false;
  state->face_up_count = 0U;
  state->raised = true; // Not until the face first turns away

  if (!prv_configure_odr(prv_effective_interval_us()) ||
      !prv_configure_fifo(prv_effective_fifo_samples())) {
    PBL_LOG_ERR("Could not configure gesture sampling");
    return -EIO;
  }
  state->moving_until = 0U;
  prv_update_poll_timer();
  return 0;
}

static int prv_set_shake_sensitivity_percent(const struct pbl_accel *accel, uint8_t percent) {
  percent = PBL_MIN(percent, 100U);
  s_dev->state->shake_threshold_mg =
      (uint16_t)(SHAKE_THRESHOLD_MAX_MG -
                 ((SHAKE_THRESHOLD_MAX_MG - SHAKE_THRESHOLD_MIN_MG) * percent) / 100);
  return 0;
}

static int prv_set_shake_sensitivity_high(const struct pbl_accel *accel, bool high) {
  if (high) {
    s_dev->state->shake_threshold_mg = SHAKE_THRESHOLD_HIGH_MG;
    return 0;
  }
  return prv_set_shake_sensitivity_percent(accel, CONFIG_SERVICE_ACCEL_MANAGER_DEFAULT_SENSITIVITY);
}

const struct pbl_accel_ops pbl_qmi8658_ops = {
  .set_shake_detection = prv_set_shake_detection,
  .set_shake_sensitivity_high = prv_set_shake_sensitivity_high,
  .set_shake_sensitivity_percent = prv_set_shake_sensitivity_percent,
  .init = prv_init,
  .set_rotated = prv_set_rotated,
  .set_sampling_interval = prv_set_sampling_interval,
  .get_sampling_interval = prv_get_sampling_interval,
  .set_num_samples = prv_set_num_samples,
  .get_max_num_samples = prv_get_max_num_samples,
  .peek = prv_peek,
};
