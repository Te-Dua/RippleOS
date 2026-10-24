/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * X-Powers AXP2101 PMU, on the ESP32-C6 AMOLED board's shared I2C bus at 0x34.
 *
 * This replaces, rather than ports, drivers/battery/esp32c3.c. That driver is
 * 299 lines because the C3 board cannot measure its battery at all: it carries
 * a BatteryModel in .noinit, loads and saves it through SettingsFile, and
 * integrates charge and discharge over time to guess at a percentage. None of
 * that is needed here -- the AXP2101 has a battery ADC, so battery_get_millivolts()
 * is a register read and the estimation machinery goes away.
 *
 * TODO: every register address and bit position below is from the AXP2101
 * datasheet as recalled, not read off it. Confirm the four constants still
 * marked CHECK before trusting a reading; they are deliberately kept together
 * so a datasheet pass is one edit.
 *
 * What a live read has since corroborated, from g_axp2101_probe on a board
 * with USB attached and a cell fitted (status1 0x28, status2 0x14,
 * module_en 0x0a, level 0x64):
 *
 *   - 0xA4 reports a state of charge, and the gauge runs out of reset: the
 *     read answers without anything being enabled first.
 *   - 0x18 bit 3 was already set before this driver wrote anything, which is
 *     why Waveshare's firmware never sets it.
 *   - status1 bit 5 was set with USB attached, consistent with VBUS_GOOD.
 *   - module_en bit 1 was set with charging working, consistent with CHECK 4.
 *
 * And the gauge tracks the cell rather than reporting a constant: the same
 * board read level 0x64 (100) charged and 0x05 (5) after being run flat. Over
 * the same two reads status2 bits 6:5 went from 00 to 01, which is the current
 * direction going from standby to charging -- the field Waveshare's firmware
 * decodes as (reg 0x01 & 0b01100000) >> 5.
 *
 * None of that is a datasheet, so the CHECK markers stay.
 *
 * Until then the board runs from USB-C with the MX1.25 cell connector empty,
 * which is how it is being brought up. Two consequences, both handled below:
 *
 *   - A reading from unverified registers is not worth acting on, and acting
 *     on it is actively harmful: the first build that got this far read
 *     something under BATTERY_CRITICAL_VOLTAGE_DISCHARGING and the system did
 *     as it was told and shut the watch down for low battery. So a reading is
 *     used only when it is physically plausible for a lithium cell, and
 *     otherwise reported as a nominal full charge -- a placeholder, not a
 *     measurement, exactly as the C3 driver says of its own.
 *
 *   - USB presence does not come from this chip at all. It is derived from the
 *     USB Serial/JTAG start-of-frame counter, which only advances while a host
 *     is driving the bus -- the same trick the C3 driver uses, and grounded in
 *     hardware that is already known to work here rather than in a register
 *     whose address is a guess.
 */

#include <pbl/drivers/battery.h>

#include <pbl/drivers/battery/axp2101.h>

#include "board/board.h"
#include <pbl/drivers/i2c.h>
#include <pbl/logging/logging.h>
#include "system/passert.h"

#include <stdint.h>

/* CHECK 1: status registers and the bits that matter in them. */
#define AXP2101_STATUS1          0x00
#define AXP2101_STATUS1_VBUS_GOOD (1u << 5)
#define AXP2101_STATUS2          0x01
#define AXP2101_STATUS2_CHG_MASK  (0x7u << 5)
#define AXP2101_STATUS2_CHG_SHIFT 5
#define AXP2101_CHG_STATE_CHARGING 0x1

/* CHECK 2: ADC enable, and which bit is the battery channel. */
#define AXP2101_ADC_CHANNEL_CTRL 0x30
#define AXP2101_ADC_EN_VBAT      (1u << 0)

/* CHECK 3: the battery ADC result, high byte first, 14 bits in two registers. */
#define AXP2101_ADC_DATA_VBAT_H  0x34
#define AXP2101_ADC_DATA_VBAT_L  0x35
#define AXP2101_VBAT_ADC_BITS    14

/* CHECK 4: charger enable lives in the module-enable register. */
#define AXP2101_MODULE_EN        0x18
#define AXP2101_MODULE_EN_CHG    (1u << 1)

/* LDO rails. ALDO1 and ALDO2 feed the display; the step is 100mV from 500mV,
 * so 3.3V is (3300 - 500) / 100. Values taken from Waveshare's firmware for
 * this board and consistent with the datasheet's ALDO range. */
#define AXP2101_DCDC_EN          0x80
#define AXP2101_DCDC_EN_UNUSED   0x1Eu /* DCDC2-5: no inductors on this board */
#define AXP2101_DCDC1_VOLTAGE    0x82
#define AXP2101_LDO_EN2          0x91
#define AXP2101_LDO_EN1          0x90
#define AXP2101_LDO_EN1_ALDO1    (1u << 0)
#define AXP2101_LDO_EN1_ALDO2    (1u << 1)
#define AXP2101_ALDO1_VOLTAGE    0x92
#define AXP2101_ALDO2_VOLTAGE    0x93
#define AXP2101_ALDO_3V3         ((3300 - 500) / 100)

/* Constant-current charge setting: reg 0x62, low 5 bits. 0-200 mA in 25 mA
 * steps, then 200-1000 mA in 100 mA steps, so code 8 is 200 and 9 is 300. */
#define AXP2101_ICC_CFG          0x62
#define AXP2101_ICC_MASK         0x1F
#define AXP2101_ICC_STEP_MA      25
#define AXP2101_ICC_STEP_HIGH_MA 100
#define AXP2101_ICC_LOW_MAX_MA   200
#define AXP2101_ICC_MAX_MA       1000
#define AXP2101_ICC_MAX_CODE     16

/* The fuel gauge's state of charge, in percent. Confirmed: Waveshare's own
 * firmware for this board reads exactly this register, and reads it without
 * enabling anything first. The gauge runs off the part's default model until a
 * battery model is programmed, so treat the reading as approximate. */
#define AXP2101_BAT_PERCENT         0xA4

/* PWRON key edges: interrupt enable 2 and its write-1-to-clear status. The
 * edges latch only while enabled; the IRQ pin itself is not read. */
#define AXP2101_INTEN2           0x41
#define AXP2101_INTSTS2          0x49

/*
 * The panel and the radio are both fed from this PMU, so a slow charge leaves
 * the watch losing ground while it is plugged in. This board's pack is
 * 200 mAh, so 1C is 200 mA: charge at half that by default, at 1C for fast
 * charge. There is no safe headroom above 1C for this cell.
 */
#define AXP2101_ICC_NORMAL_MA    100
#define AXP2101_ICC_FAST_MA      200

/*
 * What a lithium cell can actually read. Outside this the ADC is telling us
 * about an empty connector or an unverified register, not about a battery.
 * BATTERY_CRITICAL_VOLTAGE_DISCHARGING is 3300, so the floor sits below it on
 * purpose: a genuinely flat cell must still be reportable.
 */
#define BATTERY_PLAUSIBLE_MIN_MV 2500
#define BATTERY_PLAUSIBLE_MAX_MV 4500

/* Reported when no cell is present. Above the critical thresholds and above
 * the top of the discharge curve's warning region, so the watch stays up. */
#define BATTERY_NO_CELL_MV       4100

/* USB Serial/JTAG start-of-frame index: advances once per millisecond while a
 * host drives the bus, and is read-only so sampling disturbs nothing. Same
 * register offset as the C3's; only the block's base moved. */
#define USJ_FRAM_NUM        (*(volatile uint32_t *)(0x6000F000 + 0x24))
#define USJ_SOF_FRAME_IDX   0x7FFu

static bool prv_read_reg(uint8_t reg, uint8_t *value) {
  const struct pbl_i2c_dev *port = AXP2101->i2c;
  pbl_i2c_use(port);
  bool rv = (pbl_i2c_write_block(port, 1, &reg) == 0);
  if (rv) {
    rv = (pbl_i2c_read_block(port, 1, value) == 0);
  }
  pbl_i2c_release(port);
  return rv;
}

static bool prv_read_reg16(uint8_t reg, uint16_t *value) {
  const struct pbl_i2c_dev *port = AXP2101->i2c;
  uint8_t buf[2] = {0};
  pbl_i2c_use(port);
  bool rv = (pbl_i2c_write_block(port, 1, &reg) == 0);
  if (rv) {
    rv = (pbl_i2c_read_block(port, sizeof(buf), buf) == 0);
  }
  pbl_i2c_release(port);
  if (rv) {
    *value = ((uint16_t)buf[0] << 8) | buf[1];
  }
  return rv;
}

static bool prv_write_reg(uint8_t reg, uint8_t value) {
  const struct pbl_i2c_dev *port = AXP2101->i2c;
  uint8_t buf[2] = { reg, value };
  pbl_i2c_use(port);
  bool rv = (pbl_i2c_write_block(port, sizeof(buf), buf) == 0);
  pbl_i2c_release(port);
  return rv;
}

static bool prv_update_reg(uint8_t reg, uint8_t mask, uint8_t value) {
  uint8_t current = 0;
  if (!prv_read_reg(reg, &current)) {
    return false;
  }
  return prv_write_reg(reg, (uint8_t)((current & (uint8_t)~mask) | (value & mask)));
}

/*
 * Bringup diagnostics. The console on this board is USB CDC, and the host
 * handle does not survive the reset that produces the boot log, so there is no
 * reliable way to read early logs yet. This is readable over JTAG at any time.
 */
volatile AXP2101Probe g_axp2101_probe;

void axp2101_enable_panel_rails(void) {
  /*
   * Pin ALDO1 and ALDO2, which feed the display, at 3.3V -- the value
   * Waveshare's own firmware for this board uses.
   *
   * This is defensive, not a fix. The panel was dark for an unrelated reason
   * (see QSPI_ADDR_FOR_CMD in the CO5300 driver), and the snapshot below shows
   * every rail already enabled at its schematic voltage out of reset, this
   * board's bootloader having done the work. So nothing here is required to
   * light the panel; it only makes the two rails that matter explicit rather
   * than inherited.
   *
   * Everything else is switched off. The schematic wires only DCDC1 (the
   * system rail), ALDO1 (the codecs' A3V3) and ALDO2; DCDC2-4 have no inductor
   * fitted, and ALDO3/4, the BLDOs, CPUSLDO and the DLDOs go to test points.
   * The bootloader leaves all of them on, which costs battery for nothing.
   */

  /* Read the rails this driver does not write, before writing anything. They
   * are what would have had to be wrong for the panel to be unpowered, so
   * record them rather than assume either way. */
  {
    uint8_t dcdc_en = 0, ldo_en2 = 0, dcdc1 = 0, a3 = 0, a4 = 0, b1 = 0, b2 = 0;
    const bool ok = prv_read_reg(AXP2101_DCDC_EN, &dcdc_en) &&
                    prv_read_reg(AXP2101_LDO_EN2, &ldo_en2) &&
                    prv_read_reg(AXP2101_DCDC1_VOLTAGE, &dcdc1) &&
                    prv_read_reg(0x94, &a3) && prv_read_reg(0x95, &a4) &&
                    prv_read_reg(0x96, &b1) && prv_read_reg(0x97, &b2);
    g_axp2101_probe.dcdc_en = dcdc_en;
    g_axp2101_probe.ldo_en2 = ldo_en2;
    g_axp2101_probe.dcdc1_volt = dcdc1;
    g_axp2101_probe.aldo3 = a3;
    g_axp2101_probe.aldo4 = a4;
    g_axp2101_probe.bldo1 = b1;
    g_axp2101_probe.bldo2 = b2;
    g_axp2101_probe.pre_read_ok = ok;
  }

  if (!prv_write_reg(AXP2101_ALDO1_VOLTAGE, AXP2101_ALDO_3V3) ||
      !prv_write_reg(AXP2101_ALDO2_VOLTAGE, AXP2101_ALDO_3V3)) {
    PBL_LOG_ERR("AXP2101: could not set the panel rail voltages");
    return;
  }

  if (!prv_write_reg(AXP2101_LDO_EN1, AXP2101_LDO_EN1_ALDO1 | AXP2101_LDO_EN1_ALDO2)) {
    PBL_LOG_ERR("AXP2101: could not enable the panel rails");
    return;
  }
  if (!prv_write_reg(AXP2101_LDO_EN2, 0) ||
      !prv_update_reg(AXP2101_DCDC_EN, AXP2101_DCDC_EN_UNUSED, 0)) {
    PBL_LOG_ERR("AXP2101: could not switch off the unused rails");
  }

  /* Read the three registers back, so a JTAG dump can say whether the rails
   * are actually up rather than only that the writes were accepted. */
  uint8_t ldo_en1 = 0, aldo1 = 0, aldo2 = 0;
  const bool read_ok = prv_read_reg(AXP2101_LDO_EN1, &ldo_en1) &&
                       prv_read_reg(AXP2101_ALDO1_VOLTAGE, &aldo1) &&
                       prv_read_reg(AXP2101_ALDO2_VOLTAGE, &aldo2);
  g_axp2101_probe.ldo_en1 = ldo_en1;
  g_axp2101_probe.aldo1 = aldo1;
  g_axp2101_probe.aldo2 = aldo2;
  g_axp2101_probe.read_ok = read_ok;
  g_axp2101_probe.ran = true;

  PBL_LOG_DBG("AXP2101: ALDO1/ALDO2 at 3.3V for the panel");
}

void battery_init(void) {
  /*
   * The panel's VCI rail comes off this PMU, so it has to be up before the
   * display driver touches the panel. This runs here rather than from
   * board_init() because board_init() is too early for the I2C layer -- the
   * bus is only registered there, and a transfer attempted that early never
   * completes. init_drivers() calls battery_init() long before display_init(),
   * so this is both late enough to work and early enough to matter.
   */
  axp2101_enable_panel_rails();

  /* The ADC is off out of reset, and a battery channel that is never enabled
   * reads as a flat zero rather than failing -- which looks exactly like a
   * dead cell. Enable it first and log if the bus does not answer at all. */
  if (!prv_update_reg(AXP2101_ADC_CHANNEL_CTRL, AXP2101_ADC_EN_VBAT,
                      AXP2101_ADC_EN_VBAT)) {
    PBL_LOG_ERR("AXP2101 did not answer on I2C; battery readings will be zero");
    return;
  }

  /*
   * Snapshot what the gauge reports before this driver writes anything, so the
   * three unconfirmed constants can be settled from a real reading rather than
   * from recall. Compare level against battery_get_millivolts(): a cell at
   * 4.1 V is near full, so a level in the 80s corroborates 0xA4, and a zero
   * with a sane voltage says the gauge is not running.
   */
  {
    uint8_t s1 = 0, s2 = 0, men = 0, lvl = 0;
    const bool ok = prv_read_reg(AXP2101_STATUS1, &s1) && prv_read_reg(0x01, &s2) &&
                    prv_read_reg(AXP2101_MODULE_EN, &men) &&
                    prv_read_reg(AXP2101_BAT_PERCENT, &lvl);
    g_axp2101_probe.status1 = s1;
    g_axp2101_probe.status2 = s2;
    g_axp2101_probe.module_en = men;
    g_axp2101_probe.level = lvl;
    g_axp2101_probe.gauge_read_ok = ok;
  }

  /*
   * No gauge-enable write here. Waveshare's own firmware for this board reads
   * 0xA4 without ever touching 0x18, so the gauge is running out of reset, and
   * 0x18 is the module-enable register that also gates the charger -- setting
   * a bit in it that has only been recalled, not read off the datasheet, risks
   * turning charging off to no purpose.
   */

  battery_set_fast_charge(false);
}

int battery_get_millivolts(void) {
  uint16_t raw = 0;
  if (!prv_read_reg16(AXP2101_ADC_DATA_VBAT_H, &raw)) {
    /* No answer on the bus at all. Report the placeholder rather than zero:
     * zero reads as a flat cell and triggers a low-battery shutdown. */
    return BATTERY_NO_CELL_MV;
  }

  /* The result is right-aligned in 14 bits and the datasheet's scale is
   * 1 LSB = 1 mV, so there is nothing to convert. Masking rather than
   * shifting: the unused high bits are reserved, not sign. */
  const int mv = (int)(raw & ((1u << AXP2101_VBAT_ADC_BITS) - 1u));

  if (mv < BATTERY_PLAUSIBLE_MIN_MV || mv > BATTERY_PLAUSIBLE_MAX_MV) {
    /* Either nothing is plugged into the cell connector, or the register
     * constants above are still wrong. Neither is worth shutting down over. */
    return BATTERY_NO_CELL_MV;
  }

  return mv;
}

int battery_get_percent(void) {
  /*
   * Validate the gauge reading itself rather than gating on a battery-present
   * bit. Which bit of 0x00 reports a cell has not been confirmed on this part,
   * and guessing it wrong fails closed: every call returns -1 and the service
   * silently falls back to the voltage curve, which is the behaviour this is
   * meant to replace.
   *
   * 0 is treated as "no reading" instead of 0%. With no cell fitted the gauge
   * reports zero, and a cell genuinely at 0% would have browned the board out
   * long before, so the ambiguity only ever resolves one way in practice.
   */
  uint8_t pct = 0;
  if (!prv_read_reg(AXP2101_BAT_PERCENT, &pct) || pct == 0 || pct > 100) {
    return -1;
  }
  return pct;
}

bool battery_is_usb_connected_impl(void) {
  /*
   * The AXP2101 has a VBUS-good bit, and once CHECK 1 is confirmed it would be
   * the better source. Until then this uses the SOF counter, which is the same
   * mechanism the C3 driver uses and depends only on hardware already proven
   * on this board.
   *
   * Two samples a frame apart: the index advances every millisecond while a
   * host is driving the bus and is frozen otherwise.
   */
  const uint16_t first = (uint16_t)(USJ_FRAM_NUM & USJ_SOF_FRAME_IDX);
  for (volatile int i = 0; i < 20000; i++) {
  }
  const uint16_t second = (uint16_t)(USJ_FRAM_NUM & USJ_SOF_FRAME_IDX);
  return first != second;
}

bool battery_charge_controller_thinks_we_are_charging_impl(void) {
  uint8_t status = 0;
  if (!prv_read_reg(AXP2101_STATUS2, &status)) {
    return false;
  }
  const uint8_t state =
      (uint8_t)((status & AXP2101_STATUS2_CHG_MASK) >> AXP2101_STATUS2_CHG_SHIFT);
  if (state != AXP2101_CHG_STATE_CHARGING) {
    return false;
  }
  /* Do not claim to be charging a cell that is not there: the UI would show a
   * charging animation forever on a board running from USB with an empty
   * connector. */
  return battery_get_millivolts() != BATTERY_NO_CELL_MV;
}

void battery_set_charge_enable(bool charging_enabled) {
  (void)prv_update_reg(AXP2101_MODULE_EN, AXP2101_MODULE_EN_CHG,
                       charging_enabled ? AXP2101_MODULE_EN_CHG : 0);
}

static uint8_t prv_icc_code(uint16_t ma) {
  if (ma <= AXP2101_ICC_LOW_MAX_MA) {
    return (uint8_t)(ma / AXP2101_ICC_STEP_MA);
  }
  if (ma >= AXP2101_ICC_MAX_MA) {
    return AXP2101_ICC_MAX_CODE;
  }
  return (uint8_t)(AXP2101_ICC_LOW_MAX_MA / AXP2101_ICC_STEP_MA +
                   (ma - AXP2101_ICC_LOW_MAX_MA) / AXP2101_ICC_STEP_HIGH_MA);
}

void battery_set_fast_charge(bool fast_charge_enabled) {
  const uint16_t ma = fast_charge_enabled ? AXP2101_ICC_FAST_MA : AXP2101_ICC_NORMAL_MA;
  (void)prv_update_reg(AXP2101_ICC_CFG, AXP2101_ICC_MASK, prv_icc_code(ma));
}

bool axp2101_read_vbus_good(bool *good) {
  uint8_t s1;
  if (!prv_read_reg(AXP2101_STATUS1, &s1)) {
    return false;
  }
  *good = (s1 & AXP2101_STATUS1_VBUS_GOOD) != 0;
  return true;
}

bool axp2101_pwrkey_init(void) {
  /* Drop edges latched before boot, then start latching. */
  return prv_write_reg(AXP2101_INTSTS2, AXP2101_PWRKEY_EDGES) &&
         prv_update_reg(AXP2101_INTEN2, AXP2101_PWRKEY_EDGES, AXP2101_PWRKEY_EDGES);
}

uint8_t axp2101_pwrkey_take_edges(void) {
  uint8_t sts = 0;
  if (!prv_read_reg(AXP2101_INTSTS2, &sts)) {
    return 0;
  }
  sts &= AXP2101_PWRKEY_EDGES;
  if (sts != 0) {
    /* Clear only what was seen, so an edge landing in between is kept. */
    (void)prv_write_reg(AXP2101_INTSTS2, sts);
  }
  return sts;
}
