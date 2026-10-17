/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * PHY bring-up for the ESP32-C3 radio.
 *
 * ESP-IDF stores calibration data in NVS and does a partial calibration on
 * later boots. Flash writes are stubbed on this port, so there is nowhere to
 * put it: we run a full calibration every boot instead. That costs roughly
 * 100 ms and a current spike, which is acceptable on a device that boots
 * rarely. The results live in RF registers that survive as long as the modem
 * power domain stays up -- which it does, because sleep is disabled.
 */

#include "esp32c3_bt_ctrl.h"

#include <string.h>

#include "esp_phy_init.h"
#include "phy_init_data.h"

#include <pbl/logging/logging.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))

#define SYSCON_BASE            0x60026000
#define SYSTEM_WIFI_CLK_EN_REG REG32(SYSCON_BASE + 0x014)

#define SYSTEM_WIFI_CLK_WIFI_BT_COMMON_M 0x78078F

/* phy_module_enable() in IDF's periph_ctrl.c turns on the PHY calibration
 * clock and the RNG the calibration draws from, on top of the shared Wi-Fi/BT
 * clock. Without these, register_chipv7_phy() never returns. */
#define SYSTEM_WIFI_CLK_PHY_EN_M 0x400000
#define SYSTEM_WIFI_CLK_RNG_EN   (1u << 15)

#define PHY_RF_CAL_FULL 2
#define PHY_RF_CAL_PARTIAL 0
#define PHY_RF_CAL_NONE 1

/* libphy.a */
extern void register_chipv7_phy(const void *init_data, esp_phy_calibration_data_t *cal_data,
                                int cal_mode);
extern void phy_wakeup_init(void);
extern char *get_phy_version_str(void);
/* ESP32-C3 shares one radio between Wi-Fi and BLE (SOC_PHY_COMBO_MODULE). */
extern void phy_init_param_set(uint8_t param);
/* PHY init powers the USB PHY down by default because it can degrade Wi-Fi.
 * This board's only console is USB Serial/JTAG, so that would take the console
 * with it -- which looks exactly like a hang in calibration. IDF defaults
 * CONFIG_ESP_PHY_ENABLE_USB to y on the C3 for the same reason. */
extern void phy_bbpll_en_usb(bool en);
extern void phy_close_rf(void);

/* esp_phy's init data table, vendored alongside the blobs. */
/* 1.9 KB, and the calibration path needs it writable. Static rather than heap
 * so controller init does not depend on the heap being healthy. */
static esp_phy_calibration_data_t s_cal_data;

static int s_modem_refs;
static bool s_phy_enabled;

void esp32c3_bt_phy_modem_init(void) { s_modem_refs++; }

void esp32c3_bt_phy_enable(void) {
  if (s_phy_enabled) {
    return;
  }

  /* Shared Wi-Fi/BT clock must be up before touching the PHY... */
  SYSTEM_WIFI_CLK_EN_REG |= SYSTEM_WIFI_CLK_WIFI_BT_COMMON_M;
  /* ...then the calibration module's own clock and the RNG it uses. */
  SYSTEM_WIFI_CLK_EN_REG |= SYSTEM_WIFI_CLK_PHY_EN_M | SYSTEM_WIFI_CLK_RNG_EN;

  memset(&s_cal_data, 0, sizeof(s_cal_data));

  PBL_LOG_INFO("PHY version %s", get_phy_version_str());
  phy_init_param_set(1);
  phy_bbpll_en_usb(true);

  PBL_LOG_INFO("PHY: full RF calibration");
  register_chipv7_phy(&phy_init_data, &s_cal_data, PHY_RF_CAL_FULL);

  /* IDF also starts a periodic phy_track_pll timer here to compensate PLL
   * drift over temperature. It is esp_timer-based IDF source rather than a
   * blob symbol, and is an optimisation, not a requirement -- skipped until
   * there is a periodic timer to hang it on. */

  PBL_LOG_INFO("PHY: calibration done");
  s_phy_enabled = true;
}

void esp32c3_bt_phy_disable(void) {
  if (!s_phy_enabled) {
    return;
  }

  phy_close_rf();
  s_phy_enabled = false;
}
