/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Waveshare ESP32-C6-Touch-AMOLED-2.06.
 *
 * Pin assignments are from that board's own hardware documentation, not from
 * the ESP32-C6 defaults: the wiki page carries no pin table and the repo's
 * docs/hardware.md does.
 */

#include <pbl/board.h>
#include "console/dbgserial.h"
#include <pbl/kernel/work.h>

#include <pbl/drivers/uart/esp32_usj.h>
#include <pbl/drivers/audio.h>
#include <pbl/drivers/audio/esp32c6_i2s.h>
#include <pbl/drivers/charger/esp32.h>
#include <pbl/drivers/exti.h>
#include <pbl/drivers/backlight/co5300.h>
#include <pbl/drivers/display/co5300.h>
#include <pbl/drivers/touch/ft3168/ft3168.h>
#include <pbl/drivers/flash/esp32c6.h>
#include <pbl/drivers/rtc/retained.h>
#include <pbl/drivers/temp/esp32.h>
#include <pbl/drivers/vibe/none.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/i2c/esp32c6.h>
#include <pbl/drivers/battery/axp2101.h>
#include <pbl/drivers/imu/qmi8658/qmi8658.h>
#include <pbl/logging/logging.h>
#include "esp32c6_intr.h"
#include "esp32c6_sleep.h"
#include "kernel/fault_handling.h"
#include "pbl/services/bluetooth/bluetooth_ctl.h"
#include "pbl/services/light.h"

/* Debug console over the USB Serial/JTAG controller. UART0's pins are only on
 * the solder pads, so the Type-C connector is the console the board offers. */
/* 0x6000f000 here, not the C3's 0x60043000. */
PBL_UART_ESP32_USJ_DEFINE(esp32c6_usj, "usj", 0x6000F000);


/* Width and height are the render geometry, not the glass -- the driver
 * doubles into 410x502. */

/* SCLK 0 and D0..D3 on 1..4 are claimed by SPI2 through IO_MUX and so do not
 * appear here. CS and RST are driven by hand. */
static const DisplayPins s_display_pins = {
  .cs = {
    .gpio_pin = 5,
    .active_high = false,  /* CS is asserted low */
  },
  .reset = {
    .gpio_pin = 11,
    .active_high = false,  /* assert low to reset */
  },
};

const DisplayPins *const DISPLAY_PINS = &s_display_pins;

const BoardConfigPower BOARD_CONFIG_POWER = {
  .low_power_threshold = 2U,
  .battery_capacity_hours = 43U,
};

const BoardConfig BOARD_CONFIG = {
  /* Hardware ceiling the user's preference is scaled against. Unlike the C3,
   * where GPIO3 drives a constant-current LED driver's enable pin and partial
   * duty is not partial light, this panel dims itself monotonically through
   * DCS 0x51 -- so a mid setting is a usable mid setting and there is no
   * reason to pin this at full. */
  .backlight_on_percent = 100,
  .ambient_light_dark_threshold = 150,
  .ambient_k_delta_threshold = 25,
};

/*
 * BOOT is GPIO9, as in Waveshare's own firmware for this board; it is Select.
 * PWR is Back: it goes to the AXP2101's PWRON input, and through a transistor
 * (T1) to GPIO18, which reads high while it is down. The schematic's 10K
 * pull-up on GPIO18 is not fitted, so the pin's own pull-up stands in. Up and
 * Down come from touch only.
 */
const BoardConfigButton BOARD_CONFIG_BUTTON = {
  .buttons = {
    [BUTTON_ID_BACK] = {"Back", nullptr, 18, GPIO_PuPd_UP, true, PBL_INPUT_KEY_BACK},
    [BUTTON_ID_SELECT] = {"Select", nullptr, 9, GPIO_PuPd_UP, false, PBL_INPUT_KEY_SELECT},
  },
};

/* Audio: an ES8311 DAC and an ES7210 microphone ADC on I2S0, both I2C slaves;
 * the pins and the amplifier enable live in drivers/audio/esp32c6_i2s.c. */
PBL_AUDIO_DAI_STATE_DEFINE(esp32c6_i2s_tx);
static const struct pbl_audio_dai esp32c6_i2s_tx = PBL_AUDIO_DAI_INIT(
    esp32c6_i2s_tx, "i2s-tx", nullptr, &pbl_audio_esp32c6_speaker_ops);
PBL_DEVICE_REGISTER(esp32c6_i2s_tx, &esp32c6_i2s_tx.dev);
PBL_AUDIO_CARD_DEFINE(esp32c6_speaker, "speaker", &esp32c6_i2s_tx, nullptr, nullptr, 0, 0);

PBL_AUDIO_DAI_STATE_DEFINE(esp32c6_i2s_rx);
static const struct pbl_audio_dai esp32c6_i2s_rx = PBL_AUDIO_DAI_INIT(
    esp32c6_i2s_rx, "i2s-rx", nullptr, &pbl_audio_esp32c6_mic_ops);
PBL_DEVICE_REGISTER(esp32c6_i2s_rx, &esp32c6_i2s_rx.dev);
PBL_AUDIO_CARD_DEFINE(esp32c6_mic, "mic", &esp32c6_i2s_rx, nullptr, nullptr, 0, 0);


/* ── I2C0 ──────────────────────────────────────────────────────────
 *
 * One bus carries everything: the touch controller, the PMU, the IMU and the
 * RTC. That is four slaves against the C3's one; each transfer holds the bus
 * only for itself.
 */

/* Line 10. The tick takes 8 and GPIO takes 9, because line 7 is a core-local
 * interrupt on this part and nothing can be routed to it. Must agree with
 * LINE_IS_RESERVED() in soc/esp32c6/intr.c and I2C_CPU_INT_LINE in
 * soc/esp32c6/idle.c. */
PBL_I2C_ESP32C6_DEFINE(s_i2c0, "i2c0", 8 /* SDA */, 7 /* SCL */, 10 /* CPU line */, 1);

/* C handler called from the shared trampoline in kernel/arch/riscv. */
void esp32c6_i2c_isr(void) {
  pbl_i2c_esp32c6_irq_handler(&s_i2c0.bus);
}

/* ── FT3168 touch ──────────────────────────────────────────────── */

static const struct pbl_i2c_dev s_i2c_ft3168 = PBL_I2C_DEV(&s_i2c0.bus, 0x38);

static const TouchSensor s_touch_ft3168 = {
  .i2c = &s_i2c_ft3168,
  .int_exti = {
    .gpio_pin = 15,
    .pull = GPIO_PuPd_UP,
  },
  .reset = {
    .gpio_pin = 10,
    .active_high = false,
  },
  /* Render geometry, not the glass: the driver halves raw contacts before
   * they are compared against these. */
  .max_x = PBL_DISPLAY_WIDTH,
  .max_y = PBL_DISPLAY_HEIGHT,
  /* TODO: both unknown until a finger has been put on the panel. The C3's
   * panel turned out to be mounted a half turn from its display, and the y
   * half of that hid behind the gesture layer for a long time because a swipe
   * only cares about the sign of a delta. Check with absolute coordinates, not
   * with swipes. */
  .invert_x_axis = false,
  .invert_y_axis = false,
};

const TouchSensor *FT3168 = &s_touch_ft3168;

/* ── AXP2101 PMU ───────────────────────────────────────────────── */

static const struct pbl_i2c_dev s_i2c_axp2101 = PBL_I2C_DEV(&s_i2c0.bus, 0x34);

static const PmuDevice s_pmu_axp2101 = {
  .i2c = &s_i2c_axp2101,
};

const PmuDevice *const AXP2101 = &s_pmu_axp2101;

/* ── Audio codecs ──────────────────────────────────────────────── */

static const struct pbl_i2c_dev s_i2c_es8311 = PBL_I2C_DEV(&s_i2c0.bus, 0x18);
const struct pbl_i2c_dev *const I2C_ES8311 = &s_i2c_es8311;

static const struct pbl_i2c_dev s_i2c_es7210 = PBL_I2C_DEV(&s_i2c0.bus, 0x40);
const struct pbl_i2c_dev *const I2C_ES7210 = &s_i2c_es7210;

/* The panel and touch controller run off the AXP2101's ALDO rails, so the
 * rails come up as a device of their own, ahead of both. */
static int prv_panel_rails_init(const struct pbl_device *dev) {
  axp2101_enable_panel_rails();
  return 0;
}

PBL_DEVICE_STATE_DEFINE(esp32c6_panel_rails);
const struct pbl_device esp32c6_panel_rails =
    PBL_DEVICE_INIT(esp32c6_panel_rails, "rails", prv_panel_rails_init, &s_i2c0.bus.dev);
PBL_DEVICE_REGISTER(esp32c6_panel_rails, &esp32c6_panel_rails);

// Under the rails device, which switches the AXP2101's panel rails on and
// needs its I2C bus up first.
PBL_CHARGER_STATE_DEFINE(esp32c6_charger);
const struct pbl_charger esp32c6_charger =
    PBL_CHARGER_INIT(esp32c6_charger, "charger", &esp32c6_panel_rails, &pbl_charger_axp2101_ops);
PBL_DEVICE_REGISTER(esp32c6_charger, &esp32c6_charger.dev);

void board_early_init(void) {
  extern void rv_puts(const char *s);
  extern const char *esp32c6_reset_reason_name(void);
  rv_puts("[reset] ");
  rv_puts(esp32c6_reset_reason_name());
  rv_puts("\r\n");

  /* Hold off the boot's heavy load after repeated brownouts. */
  extern void esp32c6_brownout_backoff_wait(void);
  esp32c6_brownout_backoff_wait();
}

static void prv_console_flush_cb(void *data) {
  dbgserial_flush();
}

/* USB Serial/JTAG interrupt source: console input for the shell. */
#define USB_SERIAL_JTAG_INT_SRC 48

static void prv_console_isr(void *arg) {
  pbl_uart_esp32_usj_irq_handler(&esp32c6_usj);
}

void board_init(void) {
  extern void esp32c6_report_boot_diagnostics(void);
  esp32c6_report_boot_diagnostics();

  if (esp32c6_intr_alloc(USB_SERIAL_JTAG_INT_SRC, 1, false, prv_console_isr, NULL, NULL) != 0) {
    PBL_LOG_ERR("No interrupt line for console input");
  }
}

// Runs with the other devices, once logging and interrupts are up.
static int prv_board_init(const struct pbl_device *dev) {
  board_init();
  return 0;
}

PBL_DEVICE_STATE_DEFINE(esp32c6_board);
static const struct pbl_device esp32c6_board = PBL_DEVICE_INIT(esp32c6_board, "board", prv_board_init, nullptr);
PBL_DEVICE_REGISTER(esp32c6_board, &esp32c6_board);

/* ── CPU clock ──────────────────────────────────────────────────────
 *
 * The C3 does this through SYSTEM_CPU_PER_CONF's CPUPERIOD_SEL and
 * SYSTEM_SYSCLK_CONF's SOC_CLK_SEL. Neither register exists here; the clock
 * tree is PCR, and it is shaped differently enough that this is a rewrite
 * rather than a port.
 *
 * The tree, from esp-hal's esp-metadata/devices/esp32c6/clocks.toml:
 *
 *   XTAL_CLK      40 MHz
 *   PLL_CLK       480 MHz, derived from XTAL
 *   SOC_ROOT_CLK  mux: 0 XTAL, 1 PLL (SPLL), 2 RC_FAST
 *   HP_ROOT_CLK   SOC_ROOT_CLK / divisor, and the divisor is automatic --
 *                 it is 1 for the low-speed sources and 3 for PLL, so
 *                 selecting PLL gives 160 MHz without writing HS_DIV_NUM
 *   CPU_CLK       HP_ROOT_CLK / (CPU_HS_DIV_NUM + 1) when the source is PLL
 *
 * Note the two conventions in the same register pair: HP_ROOT divides by the
 * field value, CPU_HS_DIV by the field value plus one. The CPU divisors that
 * exist are 0, 1 and 3, giving 160, 80 and 40 MHz off the PLL.
 *
 * Ramped 40 -> 80 -> 160 rather than switched straight to 160, for the reason
 * the C3 ramps 20 -> 80 -> 160: a single large step in core current browns that
 * board out or glitches its USB serial/JTAG into resetting the chip. Whether
 * this board is as sensitive is unknown, so it is ramped on the assumption that
 * it might be.
 */
#define PCR_BASE               0x60096000
#define PCR_SYSCLK_CONF        (*(volatile uint32_t *)(PCR_BASE + 0x110))
#define PCR_SYSCLK_SOC_CLK_SEL_SHIFT 16
#define PCR_SYSCLK_SOC_CLK_SEL_MASK  (0x3u << PCR_SYSCLK_SOC_CLK_SEL_SHIFT)
#define PCR_SYSCLK_SOC_CLK_SEL_XTAL  (0x0u << PCR_SYSCLK_SOC_CLK_SEL_SHIFT)
#define PCR_SYSCLK_SOC_CLK_SEL_PLL   (0x1u << PCR_SYSCLK_SOC_CLK_SEL_SHIFT)

#define PCR_CPU_FREQ_CONF      (*(volatile uint32_t *)(PCR_BASE + 0x118))
#define PCR_CPU_HS_DIV_SHIFT   8
#define PCR_CPU_HS_DIV_MASK    (0xFFu << PCR_CPU_HS_DIV_SHIFT)

/* HP_ROOT is 160 MHz off the PLL, so these divide it. */
#define CPU_HS_DIV_160MHZ      0u
#define CPU_HS_DIV_80MHZ       1u

/* The ROM's own ets_delay_us() is calibrated against a stored CPU frequency,
 * and the PHY blobs use it. 0x40000048 here; the C3's is 0x40000588. */
typedef void (*RomUpdateCpuFreq)(uint32_t mhz);
#define ROM_UPDATE_CPU_FREQUENCY ((RomUpdateCpuFreq)0x40000048)

static void prv_cpu_set_hs_div(uint32_t divisor) {
  uint32_t conf = PCR_CPU_FREQ_CONF;
  conf &= ~PCR_CPU_HS_DIV_MASK;
  conf |= (divisor << PCR_CPU_HS_DIV_SHIFT);
  PCR_CPU_FREQ_CONF = conf;
}

static void prv_cpu_clock_up(void) {
  /* Set the divider before switching the source, so the first cycle on the PLL
   * is already at the lower of the two frequencies rather than at 160. */
  prv_cpu_set_hs_div(CPU_HS_DIV_80MHZ);

  uint32_t sysclk = PCR_SYSCLK_CONF;
  sysclk &= ~PCR_SYSCLK_SOC_CLK_SEL_MASK;
  sysclk |= PCR_SYSCLK_SOC_CLK_SEL_PLL;
  PCR_SYSCLK_CONF = sysclk;

  ROM_UPDATE_CPU_FREQUENCY(80);
  for (volatile int i = 0; i < 40000; i++) {
  }

  prv_cpu_set_hs_div(CPU_HS_DIV_160MHZ);
  ROM_UPDATE_CPU_FREQUENCY(160);
  for (volatile int i = 0; i < 40000; i++) {
  }

  PBL_LOG_INFO("CPU PLL 160MHz");
}

/*
 * Bring-up that has to happen after the scheduler and the launcher's own init
 * are running, called from launcher_main_loop().
 */
#ifdef CONFIG_ESP32C6_LIGHT_SLEEP
/* Assume USB until the PMU says otherwise: a light sleep with a host attached
 * takes the console and the debugger away. */
static volatile bool s_vbus_present = true;

/* No light sleep for the first minute after boot. A firmware whose sleep
 * never wakes would otherwise take USB away before it can be reflashed;
 * with this, a power cycle is enough to get it back. */
#define LIGHT_SLEEP_BOOT_GRACE_S 60
static volatile bool s_boot_grace_over;

static void prv_vbus_poll_cb(void *data) {
  static uint32_t s_seconds;
  if (++s_seconds >= LIGHT_SLEEP_BOOT_GRACE_S) {
    s_boot_grace_over = true;
  }
  bool good;
  if (axp2101_read_vbus_good(&good)) {
    s_vbus_present = good;
  }
}

Esp32c6SleepBlock esp32c6_light_sleep_blocker(bool *bt) {
  if (!s_boot_grace_over) {
    return Esp32c6SleepBlockedBootGrace;
  }
#ifndef CONFIG_ESP32C6_LIGHT_SLEEP_ON_USB
  if (s_vbus_present) {
    return Esp32c6SleepBlockedUsb;
  }
#endif
  *bt = bt_ctl_is_bluetooth_running();
  if (!*bt) {
    return Esp32c6SleepAllowed;
  }
#ifdef CONFIG_ESP32C6_LIGHT_SLEEP_BT
  extern bool pebble_ble_controller_asleep(void);
  return pebble_ble_controller_asleep() ? Esp32c6SleepAllowed : Esp32c6SleepBlockedBtAwake;
#else
  return Esp32c6SleepBlockedBtAwake;
#endif
}
#endif

//! The once-a-second jobs: the console flush, and the VBUS poll light sleep needs.
static void prv_every_second(struct pbl_work *work);
static PBL_DELAYED_WORK_DEFINE(s_every_second, prv_every_second);

static void prv_every_second(struct pbl_work *work) {
  prv_console_flush_cb(nullptr);
#ifdef CONFIG_ESP32C6_LIGHT_SLEEP
  prv_vbus_poll_cb(nullptr);
#endif
  pbl_delayed_work_schedule_next(&s_every_second, pbl_ms_to_ticks(1000));
}

void board_launcher_post_init(void) {

  prv_cpu_clock_up();

#if defined(CONFIG_ESP_BT_RUST_CONTROLLER)
  {
    extern int esp_ble_controller_start(void);
    if (esp_ble_controller_start() == 0) {
      bt_ctl_init();
      bt_ctl_set_enabled(true);
    } else {
      PBL_LOG_ERR("esp-radio controller failed to start; Bluetooth disabled");
    }
  }
#endif

  /* The USB Serial/JTAG console only pushes to the host once its 64-byte FIFO
   * fills, so an idle watch buffers its log indefinitely and a capture sees
   * nothing. One register write a second fixes that. */
  pbl_delayed_work_schedule(&pbl_sys_workq, &s_every_second, PBL_MSEC(1000));

#ifdef CONFIG_TOUCH
  extern void ft3168_set_tick_running(void);
  ft3168_set_tick_running();
#endif

  /*
   * Hand the panel to the interaction model, as the C3 does: hold the
   * brightness for backlight_get_timeout_ms(), fade out, and let every touch
   * gesture re-arm it through light_button_pressed().
   *
   * light_allow() has to come first: it defaults to false and only the settings
   * and manufacturing apps ever set it, neither of which runs here.
   *
   * This used to be light_enable(true), pinning the panel on, because touch did
   * not work and nothing would ever have raised the brightness again. Touch
   * works now, and pinning it turned out to be worse than nothing:
   * light_enable() sets the service's s_user_controlled_state, and app_manager
   * clears that on every app exit via light_reset_user_controlled(), which
   * drops the state straight to LIGHT_STATE_OFF. So opening anything from the
   * menu blanked the panel -- and on an AMOLED that is not a dim screen but a
   * black one, since the pixels are the light and brightness is DCS 0x51.
   */
  light_allow(true);
  light_enable_interaction();

#ifdef CONFIG_TOUCH
  /* Inline rather than through system_task_add_callback(): KernelBG runs at
   * priority 1 and can be starved for tens of seconds during boot, and touch
   * is also the only input here, so deferring it leaves the INT line masked
   * for as long as that takes. */
  {
    extern void touch_set_backlight_enabled(bool enabled);
    touch_set_backlight_enabled(true);
  }
#endif
}

/* ── QMI8658 IMU ───────────────────────────────────────────────── */

/* Measured on the board: with 12 o'clock up the sensor's X reads +1 g, with
 * 3 o'clock up its Y reads -1 g, and face up its Z reads +1 g. Pebble reports
 * the gravity vector (face up is z = -1000), hence the signs. */
static const ExtiConfig s_qmi8658_int1 = {
  .gpio_pin = 16,
  .pull = GPIO_PuPd_DOWN,
};

PBL_QMI8658_DEFINE(esp32c6_qmi8658, &s_i2c0.bus, 0x6B,
                   .axis_map = {[AXIS_X] = 1, [AXIS_Y] = 0, [AXIS_Z] = 2},
                   .axis_dir = {[AXIS_X] = 1, [AXIS_Y] = -1, [AXIS_Z] = -1},
                   .int1 = &s_qmi8658_int1);






/* The wall clock: the time last set, on the kernel uptime. */


/* No motor: notifications chime on the speaker instead. */
