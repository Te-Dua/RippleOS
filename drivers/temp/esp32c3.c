/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C3 on-die temperature sensor (APB_SARADC TSENS).
 *
 * The reading carries a fixed offset: the measurement range is selected
 * through a DAC that is only reachable over the analog regi2c bus, and this
 * driver leaves it at whatever the ROM left behind rather than pulling in that
 * bus. The conversion below assumes the middle range, the same default the
 * ESP-IDF HAL starts from. Differences between readings are exact; the
 * absolute value can be off by a multiple of 27.88 degrees if the ROM chose a
 * different range.
 */

#include <pbl/drivers/temperature.h>
#include <pbl/drivers/temperature/esp32.h>

#include <pbl/kernel/delay.h>

#include <inttypes.h>
#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))

#define SYSTEM_PERIP_CLK_EN1 REG32(0x600C0000 + 0x0014)
#define SYSTEM_PERIP_RST_EN1 REG32(0x600C0000 + 0x001C)
#define SYSTEM_TSENS_BIT     (1u << 10)

#define APB_SARADC_BASE  0x60040000
#define APB_TSENS_CTRL   REG32(APB_SARADC_BASE + 0x0058)
#define APB_TSENS_CTRL2  REG32(APB_SARADC_BASE + 0x005C)

/* TSENS_CTRL */
#define TSENS_OUT_MASK      0xFFu
#define TSENS_CLK_DIV_SHIFT 14
#define TSENS_PU            (1u << 22)

/* TSENS_CTRL2: clk_sel 1 = XTAL, which the CPU clock ramp does not move. */
#define TSENS_CLK_SEL_XTAL (1u << 15)

/* Suggested default, and it does not affect the measurement. */
#define TSENS_CLK_DIV 6u

/* degrees = (4386 * raw - 205200) / 10000, from the ESP-IDF HAL. */
#define TSENS_ADC_FACTOR    4386
#define TSENS_OFFSET_FACTOR 205200

/* The sensor needs to settle after power up before the first reading. */
#define TSENS_SETTLE_US 300

static int prv_init(const struct pbl_temp *temp) {
  SYSTEM_PERIP_CLK_EN1 |= SYSTEM_TSENS_BIT;
  SYSTEM_PERIP_RST_EN1 &= ~SYSTEM_TSENS_BIT;

  APB_TSENS_CTRL2 |= TSENS_CLK_SEL_XTAL;

  uint32_t ctrl = APB_TSENS_CTRL;
  ctrl &= ~(0xFFu << TSENS_CLK_DIV_SHIFT);
  ctrl |= (TSENS_CLK_DIV << TSENS_CLK_DIV_SHIFT) | TSENS_PU;
  APB_TSENS_CTRL = ctrl;

  pbl_busy_wait_us(TSENS_SETTLE_US);

  return 0;
}

static int prv_read(const struct pbl_temp *temp, int32_t *millicelsius) {
  /* Left powered, so the reading is always current. */
  int32_t raw = (int32_t)(APB_TSENS_CTRL & TSENS_OUT_MASK);

  *millicelsius = (TSENS_ADC_FACTOR * raw - TSENS_OFFSET_FACTOR) / 10;

  return 0;
}

static const struct pbl_temp_ops s_ops = {
  .init = prv_init,
  .read = prv_read,
};

PBL_TEMP_STATE_DEFINE(pbl_temp_esp32c3);
const struct pbl_temp pbl_temp_esp32c3 =
    PBL_TEMP_INIT(pbl_temp_esp32c3, "temp", nullptr, nullptr, &s_ops);
PBL_DEVICE_REGISTER(pbl_temp_esp32c3, &pbl_temp_esp32c3.dev);
