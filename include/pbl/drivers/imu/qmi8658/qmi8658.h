/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/accel.h>
#include <pbl/drivers/i2c.h>
#include <pbl/kernel/work.h>

/**
 * @defgroup drivers_imu_qmi8658 QMI8658
 * @ingroup drivers_imu
 * @brief QST QMI8658 accelerometer, on I2C.
 *
 * Only the accelerometer is used. Samples are batched in the sensor's FIFO
 * and collected from a timer rather than an interrupt.
 * @{
 */

/** @brief Bytes in one accelerometer sample: X, Y and Z, little-endian int16. */
#define QMI8658_SAMPLE_SIZE_BYTES 6
/** @brief FIFO depth in accelerometer samples, as configured. */
#define QMI8658_FIFO_SAMPLES 128

/** @brief QMI8658 runtime state. */
typedef struct QMI8658State {
  /** Watch mounted rotated 180 degrees: X and Y are inverted. */
  bool rotated;
  /** Sampling interval in microseconds, 0 when not sampling. */
  uint32_t sampling_interval_us;
  /** Samples per batch requested by the subscribers, 0 when not streaming. */
  uint16_t num_samples;
  /** Timer collecting the FIFO. */
  struct pbl_delayed_work poll_work;
  pbl_tick_t poll_period;
  /** FIFO read buffer. */
  uint8_t raw_sample_buf[QMI8658_FIFO_SAMPLES * QMI8658_SAMPLE_SIZE_BYTES];
  /** Batches delivered, for debugging. */
  uint32_t num_batches;
  /** FIFO overflows seen, for debugging. */
  uint32_t num_overflows;
} QMI8658State;

/** @brief A QMI8658. */
struct pbl_qmi8658 {
  /** Accelerometer, child of the I2C bus. */
  struct pbl_accel accel;
  /** Driver state. */
  QMI8658State *state;
  /** I2C device. */
  struct pbl_i2c_dev i2c;
  /** Sensor axis feeding each watch axis (0: X, 1: Y, 2: Z). */
  uint8_t axis_map[3];
  /** Direction of each watch axis: 1 or -1. */
  int8_t axis_dir[3];
};

/** @brief QMI8658 accelerometer operations. */
extern const struct pbl_accel_ops pbl_qmi8658_ops;

/**
 * @brief Define a QMI8658 and register it as a device.
 *
 * @param sym Symbol of the instance.
 * @param _bus I2C bus.
 * @param _addr 7-bit I2C address: 0x6B with SA0 high, 0x6A with it low.
 * @param ... Further initializers: axis_map and axis_dir.
 */
#define PBL_QMI8658_DEFINE(sym, _bus, _addr, ...)                            \
  PBL_ACCEL_STATE_DEFINE(sym);                                               \
  static QMI8658State sym##_qmi8658_state;                                   \
  const struct pbl_qmi8658 sym = {                                           \
    .accel = PBL_ACCEL_INIT(sym, "qmi8658", &(_bus)->dev, &pbl_qmi8658_ops), \
    .state = &sym##_qmi8658_state,                                           \
    .i2c = PBL_I2C_DEV(_bus, _addr),                                         \
    __VA_ARGS__,                                                             \
  };                                                                         \
  PBL_DEVICE_REGISTER(sym, &sym.accel.dev)

/** @} */
