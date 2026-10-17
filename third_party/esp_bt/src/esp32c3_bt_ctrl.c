/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Bring-up for the prebuilt ESP32-C3 BLE controller.
 *
 * This is a heavily reduced stand-in for ESP-IDF v5.4.4's
 * components/bt/controller/esp32c3/bt.c. That file is ~2400 lines, but almost
 * all of it serves features this port does not use: modem sleep, MAC/BB
 * power-down retention, Wi-Fi coexistence, dual-core IPC, controller logging
 * and NVS-backed PHY calibration. With those out, the enable path is short.
 *
 * Order matters and is taken from IDF:
 *   power domain on -> mem init -> OSI register -> lpclk -> module clk/reset
 *   -> btdm_controller_init -> phy enable -> bt_bb_v2_init_cmplx
 *   -> btdm_controller_enable
 */

#include "esp32c3_bt_ctrl.h"

#include <string.h>

#include "esp32c3_bt_osi.h"

#include "esp_bt.h"

#include <pbl/kernel/delay.h>
#include "kernel/pbl_malloc.h"
#include <pbl/logging/logging.h>
#include "system/passert.h"

#define REG32(addr) (*(volatile uint32_t *)(addr))

/* RTC_CNTL: Bluetooth power domain. */
#define RTC_CNTL_BASE        0x60008000
#define RTC_CNTL_DIG_PWC_REG REG32(RTC_CNTL_BASE + 0x088)
#define RTC_CNTL_DIG_ISO_REG REG32(RTC_CNTL_BASE + 0x08C)
#define RTC_CNTL_BT_FORCE_PD    (1u << 11)
#define RTC_CNTL_BT_FORCE_ISO   (1u << 22)
/* The radio sits in a shared Wi-Fi/BT ("modem") power domain. Releasing only
 * the BT bits leaves it powered down and isolated, and every PHY register
 * access then reads back garbage -- which looks like register_chipv7_phy()
 * hanging. IDF does this in esp_wifi_bt_power_domain_on(). */
#define RTC_CNTL_WIFI_FORCE_PD  (1u << 17)
#define RTC_CNTL_WIFI_FORCE_ISO (1u << 28)

/* SYSCON: Wi-Fi/BT shared clock and reset. */
#define SYSCON_BASE             0x60026000
#define SYSTEM_WIFI_CLK_EN_REG  REG32(SYSCON_BASE + 0x014)
#define SYSTEM_WIFI_RST_EN_REG  REG32(SYSCON_BASE + 0x018)

/* periph_ll_get_clk_en_mask(PERIPH_WIFI_BT_COMMON_MODULE) in IDF's
 * hal/esp32c3/clk_gate_ll.h. PERIPH_BT_MODULE's own clock mask is 0 on this
 * part -- the BT clock rides on the shared bits. */
#define SYSTEM_WIFI_CLK_WIFI_BT_COMMON_M 0x78078F

/*
 * The full radio clock set ESP-IDF turns on in esp_perip_clk_init() during
 * system startup -- which is why neither bt.c nor esp_phy repeats it, and why
 * PebbleOS never gets it: our startup only clocks UART, SYSTIMER, USB and
 * TIMG. It is a good deal broader than WIFI_BT_COMMON and covers the blocks
 * the link layer's exchange memory lives behind. Value and the SDIO clearing
 * are taken from esp-rs/esp-hal esp-radio radio_clocks/clocks_ll/esp32c3.rs,
 * which reimplements the same startup step for bare-metal Rust.
 */
#define SYSTEM_WIFI_CLK_EN_ALL 0x00FB9FCF
#define WIFI_BT_SDIO_CLK       ((1u << 5) | (1u << 12))

/* periph_ll_get_rst_en_mask(PERIPH_BT_MODULE): BTBB, BTBB_REG, RW_BTMAC,
 * RW_BTLP, RW_BTMAC_REG, RW_BTLP_REG. */
#define SYSTEM_BT_RST_MASK \
  ((1u << 3) | (1u << 13) | (1u << 9) | (1u << 10) | (1u << 11) | (1u << 12))

/* MODEM_RESET_FIELD_WHEN_PU: pulsed once as the modem domain comes up.
 * WIFIBB, FE, WIFIMAC, BTBB, BTMAC, RW_BTMAC, RW_BTMAC_REG, BTBB_REG. */
#define MODEM_RESET_FIELD_WHEN_PU                                       \
  ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 9) | \
   (1u << 11) | (1u << 13))

/* Provided by libbtdm_app.a / ROM. */
/* IDF wraps this in a static btdm_controller_mem_init(); it is the only
 * thing that function does. Lives in ROM. */
extern void btdm_controller_rom_data_init(void);
/* The controller and PHY libraries report through ROM's ets_printf, which goes
 * to UART0 -- not the USB console this board actually exposes. ets_install_putc1
 * redirects it, so their diagnostics land where we can read them. */
extern void ets_install_putc1(void (*putc)(char c));
extern int btdm_osi_funcs_register(void *osi_funcs);
extern int btdm_controller_init(esp_bt_controller_config_t *cfg);
extern int btdm_controller_enable(esp_bt_mode_t mode);
extern void btdm_controller_disable(void);
extern void btdm_controller_deinit(void);
extern const char *btdm_controller_get_compile_version(void);
extern int btdm_controller_get_mode(void);
/* Both return true on success, not 0. */
extern bool btdm_lpclk_select_src(uint32_t sel);
extern bool btdm_lpclk_set_div(uint32_t div);
extern void sdk_config_extend_set_pll_track(bool enable);

/* Vendor HCI commands NimBLE relies on; harmless to enable now. */
extern void scan_stack_enableAdvFlowCtrlVsCmd(bool en);
extern void adv_stack_enableClearLegacyAdvVsCmd(bool en);
extern void advFilter_stack_enableDupExcListVsCmd(bool en);
extern void chanSel_stack_enableSetCsaVsCmd(bool en);

/* libphy.a / libbtbb.a */
extern void bt_bb_v2_init_cmplx(int print_version);

/* Programs the radio arbiter's packet traffic priorities. IDF calls this
 * unconditionally after btdm_controller_enable(), coexistence or not. */
extern void coex_pti_v2(void);
/* Debug helper inside the controller: dumps the exchange-memory base registers
 * through ets_printf. */
extern void r_emi_em_base_reg_show(void);
/* Establishes the controller's exchange-memory mapping. Nothing in our image
 * references it, and the link layer asserts (emi.c:164) without it. */
extern void r_emi_em_base_init(void);

#define BTDM_LPCLK_SEL_XTAL 0 /* IDF: XTAL=0, XTAL32K=1, RTC_SLOW=2, 8M=3 */
#define XTAL_FREQ_MHZ       40

/* The controller allocates a copy of the OSI table; it must outlive init. */
static struct osi_funcs_t *s_osi_funcs;
static bool s_inited;
static bool s_enabled;

static void prv_bt_putc(char c) {
  volatile uint32_t *fifo = (volatile uint32_t *)0x60043000;
  volatile uint32_t *conf = (volatile uint32_t *)0x60043004;

  for (int i = 0; i < 20000; i++) {
    if (*conf & (1u << 1)) {
      break;
    }
  }
  *fifo = (uint32_t)(unsigned char)c;
  *conf = 1u; /* WR_DONE every char: assertions are worth the packet overhead */
}

static void prv_power_domain_on(void) {
  /* Bluetooth first, then the shared modem domain, mirroring IDF's
   * esp_bt_power_domain_on() -> esp_wifi_bt_power_domain_on(). */
  RTC_CNTL_DIG_PWC_REG &= ~RTC_CNTL_BT_FORCE_PD;
  RTC_CNTL_DIG_ISO_REG &= ~RTC_CNTL_BT_FORCE_ISO;

  RTC_CNTL_DIG_PWC_REG &= ~RTC_CNTL_WIFI_FORCE_PD;
  pbl_busy_wait_us(10);

  SYSTEM_WIFI_CLK_EN_REG =
      (SYSTEM_WIFI_CLK_EN_REG & ~WIFI_BT_SDIO_CLK) | SYSTEM_WIFI_CLK_EN_ALL;

  /* Reset the modem while it powers up. */
  SYSTEM_WIFI_RST_EN_REG |= MODEM_RESET_FIELD_WHEN_PU;
  SYSTEM_WIFI_RST_EN_REG &= ~MODEM_RESET_FIELD_WHEN_PU;

  RTC_CNTL_DIG_ISO_REG &= ~RTC_CNTL_WIFI_FORCE_ISO;
}

static void prv_module_clk_enable(void) {
  SYSTEM_WIFI_CLK_EN_REG |= SYSTEM_WIFI_CLK_WIFI_BT_COMMON_M;

  SYSTEM_WIFI_RST_EN_REG |= SYSTEM_BT_RST_MASK;
  SYSTEM_WIFI_RST_EN_REG &= ~SYSTEM_BT_RST_MASK;
}

int esp32c3_bt_controller_init(void) {
  if (s_inited) {
    return 0;
  }

  esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();

  ets_install_putc1(prv_bt_putc);
  esp32c3_bt_phy_modem_init();
  prv_power_domain_on();

  btdm_controller_rom_data_init();

  s_osi_funcs = kernel_malloc(sizeof(*s_osi_funcs));
  if (s_osi_funcs == NULL) {
    return -1;
  }
  memcpy(s_osi_funcs, &g_esp32c3_osi_funcs, sizeof(*s_osi_funcs));

  /* Validates _magic and _version. The only cheap signal that the vendored
   * binary and our table have drifted apart -- never ignore it. */
  if (btdm_osi_funcs_register(s_osi_funcs) != 0) {
    PBL_LOG_ERR("BLE: OSI function table rejected (ABI mismatch?)");
    return -1;
  }

  PBL_LOG_DBG("BLE controller version [%s]", btdm_controller_get_compile_version());

  /* Sleep is off, so all btdm_low_power_mode_init() does that still matters is
   * point the low-power clock at the main crystal. */
  if (!btdm_lpclk_select_src(BTDM_LPCLK_SEL_XTAL) ||
      !btdm_lpclk_set_div(XTAL_FREQ_MHZ)) {
    PBL_LOG_ERR("BLE: low-power clock setup failed");
    return -1;
  }

  PBL_LOG_DBG("BLE: lpclk ok, enabling module clocks");
  prv_module_clk_enable();

  PBL_LOG_DBG("BLE: calling btdm_controller_init");
  int rc = btdm_controller_init(&cfg);
  if (rc != 0) {
    PBL_LOG_ERR("BLE: btdm_controller_init failed (%d)", rc);
    return -1;
  }

  PBL_LOG_DBG("BLE: controller init returned ok");

  /*
   * Do NOT enable the vendor-specific command extensions here. IDF calls
   * scan_stack_enableAdvFlowCtrlVsCmd() and friends for the ESP32, C2, C5 and
   * C6 -- never for the C3. Turning on advertising flow control makes the
   * controller wait for host-granted credits before it transmits, so
   * LE Set Advertising Enable returns 0x00 and the radio stays silent.
   */
  s_inited = true;
  return 0;
}

int esp32c3_bt_controller_enable(void) {
  if (!s_inited) {
    return -1;
  }
  if (s_enabled) {
    return 0;
  }

  /* Init order per IDF: phy -> baseband -> controller. */
  PBL_LOG_DBG("BLE: enabling PHY");
  esp32c3_bt_phy_enable();
  PBL_LOG_DBG("BLE: PHY ok, init baseband");
  bt_bb_v2_init_cmplx(1);
  PBL_LOG_DBG("BLE: baseband ok, pll track off");
  sdk_config_extend_set_pll_track(false);

  PBL_LOG_DBG("BLE: enabling controller");

  int rc = btdm_controller_enable(ESP_BT_MODE_BLE);
  if (rc != 0) {
    PBL_LOG_ERR("BLE: btdm_controller_enable failed (%d)", rc);
    esp32c3_bt_phy_disable();
    return -1;
  }

  PBL_LOG_DBG("BLE: btdm_controller_enable returned");
  coex_pti_v2();
  s_enabled = true;
  PBL_LOG_DBG("BLE controller enabled");
  return 0;
}

bool esp32c3_bt_controller_is_enabled(void) { return s_enabled; }
