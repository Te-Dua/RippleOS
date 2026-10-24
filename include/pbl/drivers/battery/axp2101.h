#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Rail registers read back after the panel rails are enabled, for JTAG. */
typedef struct {
  uint8_t ldo_en1;  /* 0x90: bit 0 ALDO1, bit 1 ALDO2 */
  uint8_t aldo1;    /* 0x92: 100mV steps from 500mV, so 3.3V is 28 */
  uint8_t aldo2;    /* 0x93 */
  bool read_ok;     /* every read back answered */
  bool ran;         /* axp2101_enable_panel_rails() got this far at all */

  /* The rails Waveshare's firmware switches off and this driver leaves alone.
   * Read before anything is written to them: cutting a rail the board is
   * running on is not something to do on a guess. */
  uint8_t dcdc_en;    /* 0x80 */
  uint8_t ldo_en2;    /* 0x91: BLDOs, CPUSLDO, DLDOs */
  uint8_t dcdc1_volt; /* 0x82: 100mV steps from 1500mV, so 3.3V is 18 */
  uint8_t aldo3;      /* 0x94 */
  uint8_t aldo4;      /* 0x95 */
  uint8_t bldo1;      /* 0x96 */
  uint8_t bldo2;      /* 0x97 */
  bool pre_read_ok;
  /* Fuel-gauge bringup, read before this driver writes anything. 0xA4 is
   * confirmed to be the state of charge (Waveshare's own firmware for this
   * board reads exactly that register); the rest are here to settle which bit
   * of 0x00/0x01 reports a battery and whether the gauge needs enabling at
   * all. */
  uint8_t status1;    /* 0x00 */
  uint8_t status2;    /* 0x01 */
  uint8_t module_en;  /* 0x18 */
  uint8_t level;      /* 0xA4 */
  bool gauge_read_ok;
} AXP2101Probe;

extern volatile AXP2101Probe g_axp2101_probe;

/*
 * Bring up the AXP2101 rails the AMOLED needs (ALDO1 and ALDO2 at 3.3V).
 *
 * Call this before the display driver resets the panel. It only raises rails,
 * so it is safe to call whatever else the PMU is already powering.
 */
void axp2101_enable_panel_rails(void);

/* PWRON key edges in IRQ status 2. PWRON is active low, so the falling edge
 * is the press. */
#define AXP2101_PWRKEY_RELEASED (1u << 0)
#define AXP2101_PWRKEY_PRESSED  (1u << 1)
#define AXP2101_PWRKEY_EDGES    (AXP2101_PWRKEY_RELEASED | AXP2101_PWRKEY_PRESSED)

/* Clear stale PWRON edges and start latching new ones. */
bool axp2101_pwrkey_init(void);

/* Return the PWRON edges latched since the last call, and clear them. */
uint8_t axp2101_pwrkey_take_edges(void);

//! Reads the PMU's VBUS-good bit. Returns false if the read failed.
bool axp2101_read_vbus_good(bool *good);
