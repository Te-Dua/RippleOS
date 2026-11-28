/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <inttypes.h>

#include <pbl/drivers/accel.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/imu/qmi8658/qmi8658.h>
#include <pbl/drivers/rtc.h>
#include <pbl/kernel/delay.h>
#include <pbl/logging/logging.h>
#include <pbl/services/imu/units.h>
#include <pbl/services/new_timer/new_timer.h>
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
//   to.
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
#define QMI8658_CTRL9         0x0AU
#define QMI8658_FIFO_WTM_TH   0x13U
#define QMI8658_FIFO_CTRL     0x14U
#define QMI8658_FIFO_SMPL_CNT 0x15U
#define QMI8658_FIFO_DATA     0x17U
#define QMI8658_STATUSINT     0x2DU
#define QMI8658_STATUS0       0x2EU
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
  pbl_i2c_use(&s_dev->i2c);
  const bool ret = pbl_i2c_write_register(&s_dev->i2c, reg, val) == 0;
  pbl_i2c_release(&s_dev->i2c);
  return ret;
}

static bool prv_read(uint8_t reg, uint8_t *data, uint16_t len) {
  pbl_i2c_use(&s_dev->i2c);
  const bool ret = pbl_i2c_read_register_block(&s_dev->i2c, reg, len, data) == 0;
  pbl_i2c_release(&s_dev->i2c);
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

static void prv_raw_to_mg(const uint8_t *raw, AccelDriverSample *sample) {
  sample->x = prv_axis_raw_mg(AXIS_X, raw);
  sample->y = prv_axis_raw_mg(AXIS_Y, raw);
  sample->z = prv_axis_raw_mg(AXIS_Z, raw);
}

static uint64_t prv_get_curr_system_time_us(void) {
  time_t time_s;
  uint16_t time_ms;

  rtc_get_time_ms(&time_s, &time_ms);

  return (((uint64_t)time_s) * 1000 + time_ms) * 1000ULL;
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
  const uint16_t samples = (uint16_t)MIN(bytes / QMI8658_SAMPLE_SIZE_BYTES, QMI8658_FIFO_SAMPLES);
  if (cnt[1] & QMI8658_FIFO_STATUS_OVERFLOW) {
    s_dev->state->num_overflows++;
    PBL_LOG_WRN("FIFO overflowed");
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
                  (uint16_t)MIN(QMI8658_FIFO_CHUNK_BYTES, total - off));
  }

  // Writing FIFO_CTRL ends the read and lets the FIFO fill again
  if (!prv_write(QMI8658_FIFO_CTRL, QMI8658_FIFO_CTRL_STREAM_128)) {
    PBL_LOG_ERR("Could not write FIFO_CTRL");
  }

  if (!ok) {
    PBL_LOG_ERR("Could not read FIFO data");
    return;
  }

  prv_report_samples(samples);
}

static void prv_poll_timer_cb(void *data) {
  pbl_accel_lock(&s_dev->accel);
  if (s_dev->state->num_samples > 0U) {
    prv_collect_fifo();
  }
  pbl_accel_unlock(&s_dev->accel);
}

static void prv_update_poll_timer(void) {
  QMI8658State *state = s_dev->state;

  if (state->num_samples == 0U || state->sampling_interval_us == 0U) {
    new_timer_stop(state->poll_timer);
    return;
  }
  const uint32_t batch = MIN(state->num_samples, QMI8658_POLL_MAX_SAMPLES);
  const uint32_t period_ms = MAX((batch * state->sampling_interval_us) / 1000U, 1U);
  new_timer_start(state->poll_timer, period_ms, prv_poll_timer_cb, NULL,
                  TIMER_START_FLAG_REPEATING);
}

static bool prv_set_accel_enabled(bool on) {
  return prv_write(QMI8658_CTRL7, on ? QMI8658_CTRL7_AEN : 0U);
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
        !prv_write(QMI8658_FIFO_WTM_TH, (uint8_t)MIN(num_samples, QMI8658_FIFO_SAMPLES)) ||
        !prv_write(QMI8658_FIFO_CTRL, QMI8658_FIFO_CTRL_STREAM_128)) {
      return false;
    }
  }
  return prv_set_accel_enabled(s_dev->state->sampling_interval_us != 0U);
}

////////////////////////////////////////////////////////////////////////////////
// Accelerometer interface
////////////////////////////////////////////////////////////////////////////////

static int prv_init(const struct pbl_accel *accel) {
  uint8_t val = 0U;

  s_dev = container_of(accel, const struct pbl_qmi8658, accel);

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

  s_dev->state->poll_timer = new_timer_create();

  return 0;
}

static int prv_set_sampling_interval(const struct pbl_accel *accel, uint32_t interval_us,
                                     uint32_t *actual_us) {
  if (!prv_configure_odr(interval_us)) {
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
  num_samples = MIN(num_samples, QMI8658_POLL_MAX_SAMPLES);

  // Salvage what is queued before the FIFO is reset
  if (s_dev->state->num_samples > 0U) {
    prv_collect_fifo();
  }

  if (!prv_configure_fifo((uint16_t)num_samples)) {
    PBL_LOG_ERR("Could not configure FIFO");
    return -EIO;
  }
  s_dev->state->num_samples = (uint16_t)num_samples;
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

static int prv_peek(const struct pbl_accel *accel, AccelDriverSample *data) {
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

const struct pbl_accel_ops pbl_qmi8658_ops = {
  .init = prv_init,
  .set_rotated = prv_set_rotated,
  .set_sampling_interval = prv_set_sampling_interval,
  .get_sampling_interval = prv_get_sampling_interval,
  .set_num_samples = prv_set_num_samples,
  .get_max_num_samples = prv_get_max_num_samples,
  .peek = prv_peek,
};
