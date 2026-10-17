/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "board/board.h"
#include "console/dbgserial.h"
#include "pbl/services/regular_timer.h"

#include <pbl/drivers/uart/qemu.h>
#include <pbl/drivers/speaker/qemu/audio.h>
#include <pbl/drivers/mic/qemu/mic_definitions.h>
#include <pbl/drivers/exti.h>
#include <pbl/drivers/ambient/posix.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/i2c/esp32c3.h>
#include <pbl/drivers/imu/posix.h>
#include <pbl/logging/logging.h>
#include "kernel/fault_handling.h"
#include "pbl/services/bluetooth/bluetooth_ctl.h"
#include "pbl/services/light.h"
#include <pbl/logging/logging.h>

// Debug console over the USB Serial/JTAG controller. UART0 (GPIO20/21) is
// only broken out on the JST header, so the USB connector is the console the
// board actually offers.
static UARTDeviceState s_dbg_uart_state = {};

static struct UARTDevice DBG_UART_DEVICE = {
  .state = &s_dbg_uart_state,
  .base_addr = 0x60043000,  /* ESP32-C3 USB Serial/JTAG */
  .irqn = UART2_IRQn,
};

UARTDevice *const DBG_UART = (UARTDevice *)&DBG_UART_DEVICE;

// Second UART reference (reuse UART0 — ESP32-C3 only has 2 UARTs)
static UARTDeviceState s_qemu_uart_state = {};

static struct UARTDevice QEMU_UART_DEVICE = {
  .state = &s_qemu_uart_state,
  .base_addr = 0x60000000,  /* Same UART0 */
  .irqn = UART1_IRQn,
};

UARTDevice *const QEMU_UART = (UARTDevice *)&QEMU_UART_DEVICE;

// Display device — GC9A01 round LCD via SPI
// The actual display device struct is defined by the GC9A01 driver.
// Use a simple stub here; the driver manages SPI pins internally.
static QemuDisplayDevice s_display = {
  .base_addr = 0,
  .fb_addr = 0,
  .width = 240,
  .height = 240,
  .bpp = 8,
  .irqn = DISPLAY_IRQn,
};

DisplayDevice *const DISPLAY = &s_display;

const BoardConfigPower BOARD_CONFIG_POWER = {
  .low_power_threshold = 2U,
  .battery_capacity_hours = 48U,
};

const BoardConfig BOARD_CONFIG = {
  /* Hardware ceiling the user's brightness preference is scaled against, not
   * a preference itself. Held at 40 for a while on the theory that full
   * brightness browned the board out; that was wrong twice over -- the resets
   * were the battery driver sweeping the brownout comparator, and until the
   * display driver stopped seizing GPIO3 the backlight was pinned at full
   * brightness regardless of what this said, browning out nothing. */
  /* Full brightness: on this panel partial duty is not partial light. GPIO3
   * appears to drive the enable pin of a constant-current LED driver rather
   * than switching the LEDs, so it restarts on every PWM pulse instead of
   * averaging. Measured on hardware -- 100% is bright and readable, 50% is
   * barely visible in a lit room, and there is no ambient sensor to compensate
   * with. The screen timeout, not dimming, is what saves the battery here.
   * shell/normal/prefs.c defaults BACKLIGHT_INTENSITY_DEFAULT to max for the
   * same reason. */
  .backlight_on_percent = 100,
  .ambient_light_dark_threshold = 150,
  .ambient_k_delta_threshold = 25,
};

const BoardConfigButton BOARD_CONFIG_BUTTON = {
  .buttons = {
    [BUTTON_ID_BACK] = {"Back", nullptr, 0, GPIO_PuPd_NOPULL, true, PBL_INPUT_KEY_BACK},
    [BUTTON_ID_UP] = {"Up", nullptr, 1, GPIO_PuPd_UP, false, PBL_INPUT_KEY_UP},
    /* GPIO9 boot button */
    [BUTTON_ID_SELECT] = {"Select", nullptr, 9, GPIO_PuPd_UP, false, PBL_INPUT_KEY_SELECT},
    [BUTTON_ID_DOWN] = {"Down", nullptr, 3, GPIO_PuPd_UP, false, PBL_INPUT_KEY_DOWN},
  },
  .timer = nullptr,
  .timer_irqn = TIMER0_IRQn,
};

// Audio device (stub — no audio hardware on ESP32-2424S012)
static struct AudioState s_audio_state;
static struct AudioDevice AUDIO_DEVICE = {
  .state = &s_audio_state,
  .base_addr = 0,
  .irqn = AUDIO_IRQn,
};
AudioDevice *const AUDIO = (AudioDevice *)&AUDIO_DEVICE;

// Microphone (stub)
static MicDeviceState s_mic_state;
static MicDevice MIC_DEVICE = {
  .state = &s_mic_state,
  .channels = 1,
};
MicDevice *const MIC = &MIC_DEVICE;

// ── I2C bus (I2C_EXT0 → CST816D touch controller) ─────────────────

PBL_I2C_ESP32C3_DEFINE(s_i2c0, "i2c0", 4 /* SDA */, 5 /* SCL */, 8 /* CPU line */, 1);

static const struct pbl_i2c_dev s_i2c_cst816 = PBL_I2C_DEV(&s_i2c0.bus, 0x15);

/* C handler called from the I2C CPU line's trap trampoline. */
void esp32c3_i2c_isr(void) {
  pbl_i2c_esp32c3_irq_handler(&s_i2c0.bus);
}

// ── CST816D touch sensor ───────────────────────────────────────────

static const TouchSensor s_touch_cst816 = {
  .i2c = &s_i2c_cst816,
  .int_exti = {
    .gpio_pin = 0,        /* GPIO0 = CST816D INT */
    .pull = GPIO_PuPd_UP,
  },
  .reset = {
    .gpio_pin = 1,        /* GPIO1 = CST816D RST */
    .active_high = false,  /* assert low to reset */
  },
  .max_x = 240,
  .max_y = 240,
  /* The touch panel is mounted rotated a half turn from the display: both axes
   * run opposite it. x showed up first, as BACK and SELECT swapped. y hid
   * behind the gesture layer -- a swipe only cares about the sign of a delta,
   * so a mirrored y merely looked like the wrong scroll convention, and was
   * "fixed" as one. An app reading absolute coordinates sees straight through
   * that: a keypad's bottom row registers as its top row. */
  .invert_x_axis = true,
  .invert_y_axis = true,
};

const TouchSensor *CST816 = &s_touch_cst816;

void board_early_init(void) {
  extern void rv_puts(const char *s);
  extern const char *esp32c3_reset_reason_name(void);
  rv_puts("[reset] ");
  rv_puts(esp32c3_reset_reason_name());
  rv_puts("\r\n");

  /* Hold off the boot's heavy load after repeated brownouts. */
  extern void esp32c3_brownout_backoff_wait(void);
  esp32c3_brownout_backoff_wait();
}

static void prv_console_flush_cb(void *data) {
  dbgserial_flush();
}

void board_init(void) {
  extern void esp32c3_report_boot_diagnostics(void);
  esp32c3_report_boot_diagnostics();
}

/* Bring-up that has to happen after the scheduler and the launcher's own init
 * are running, called from launcher_main_loop(). It lived inline in the shared
 * kernel event loop, where 138 lines of SYSTIMER, PLL register writes and radio
 * start-up sat behind #if defined(CONFIG_SOC_ESP32C3). */
void board_launcher_post_init(void) {
  /* All init complete — safe to enable SYSTIMER tick now.
   * system_task, new_timer_service, and app tasks are ready to be scheduled.
   * mtvec = TIMER_CMP_INT (set in prv_startup, never overwritten). */
  extern void esp32c3_tick_start(void);
  esp32c3_tick_start();

  /* Switch CPU to PLL at 160 MHz, APB at 80 MHz.
   *
   * Register map (system_reg.h, base 0x600C0000):
   *   CPU_PER_CONF  +0x008  bits[1:0] = CPUPERIOD_SEL: 0=80MHz, 1=160MHz
   *   SYSCLK_CONF   +0x058  bits[11:10] = SOC_CLK_SEL: 0=XTAL, 1=PLL, 3=FOSC
   *
   * BBPLL (480 MHz) is started by the ROM before our entry point.
   * ROM leaves SOC_CLK_SEL=0 (XTAL, 40 MHz) and PRE_DIV_CNT=1 (÷2 = 20 MHz).
   * CPUPERIOD_SEL must be set before switching SOC_CLK_SEL to avoid a
   * transient at the wrong divider ratio.
   *
   * UART SCLK = XTAL (UART_SCLK_SEL=3, confirmed), I2C = XTAL — both safe.
   * Flash SPI clock = APB/(CLKCNT_N+1) = 80/4 = 20 MHz — within flash limits. */
  {
#define PRV_CPU_PER_CONF  (*(volatile uint32_t *)0x600C0008)
#define PRV_SYSCLK_CONF   (*(volatile uint32_t *)0x600C0058)
    /* Order is ESP-IDF's rtc_clk_cpu_freq_to_pll_mhz(): CPUPERIOD_SEL, then
     * PRE_DIV_CNT, then SOC_CLK_SEL. The SOC_CLK_SEL write is what commits a new
     * CPUPERIOD_SEL, so the second step repeats it -- setting CPUPERIOD_SEL alone
     * after the switch leaves the CPU at 80 MHz. ets_update_cpu_frequency()
     * recalibrates the ROM's ets_delay_us(), which the PHY blobs use.
     *
     * Ramp 20 -> 80 -> 160 rather than jumping straight to 160: the single ~4x
     * step in core current browns this board out (0x0f) or glitches the USB
     * serial/JTAG into resetting the chip (0x15). */
    extern void ets_update_cpu_frequency(uint32_t mhz);

    PRV_CPU_PER_CONF = (PRV_CPU_PER_CONF & ~0x3u);          /* CPUPERIOD_SEL=0: 80 MHz */
    PRV_SYSCLK_CONF  = (PRV_SYSCLK_CONF  & ~0x3FFu);        /* PRE_DIV_CNT=0 */
    PRV_SYSCLK_CONF  = (PRV_SYSCLK_CONF  & ~(0x3u << 10)) | (0x1u << 10);  /* SOC_CLK_SEL=PLL */
    ets_update_cpu_frequency(80);
    for (volatile int i = 0; i < 40000; i++) {}

    /* Stay at 80 MHz when this boot is recovering from repeated brownouts:
     * half the core clock is roughly half the core current, and getting the
     * watch running again matters more than its speed. */
    if (!g_esp32c3_brownout_backoff) {
      PRV_CPU_PER_CONF = (PRV_CPU_PER_CONF & ~0x3u) | 0x1u; /* CPUPERIOD_SEL=1: 160 MHz */
      PRV_SYSCLK_CONF  = (PRV_SYSCLK_CONF  & ~(0x3u << 10)) | (0x1u << 10);  /* commit */
      ets_update_cpu_frequency(160);
      for (volatile int i = 0; i < 40000; i++) {}
    }
    /* APB is 80 MHz either way; the PHY library reads this back from RTC storage. */
#define PRV_RTC_APB_FREQ_REG (*(volatile uint32_t *)0x600080BC)
    PRV_RTC_APB_FREQ_REG = ((80000000u >> 12) & 0xFFFF) | (((80000000u >> 12) & 0xFFFF) << 16);
    PBL_LOG_INFO("CPU %s", g_esp32c3_brownout_backoff ? "PLL 80MHz (brownout backoff)"
                                                      : "PLL 160MHz");
  }

#if defined(CONFIG_ESP_BT_RUST_CONTROLLER)
  /* Rust/esp-radio controller. CONFIG_ESP_BT_AUTOSTART may also be set but
   * its C implementation is excluded when the Rust controller is selected,
   * so check CONFIG_ESP_BT_RUST_CONTROLLER first. */
  {
    extern int esp_ble_controller_start(void);
    if (esp_ble_controller_start() == 0) {
      bt_ctl_init();
      bt_ctl_set_enabled(true);
    } else {
      PBL_LOG_ERR("esp-radio controller failed to start; Bluetooth disabled");
    }
  }
#elif defined(CONFIG_ESP_BT_AUTOSTART)
  /* After the PLL switch: RF calibration runs with APB at 80 MHz, which is
   * what ESP-IDF always does. */
  {
    extern void esp32c3_bt_autostart(void);
    esp32c3_bt_autostart();
  }
#endif

  /* The USB-Serial-JTAG console only pushes bytes to the host once its 64-byte FIFO fills, so an
   * idle watch buffers its log indefinitely and a capture sees nothing until something noisy
   * happens. Flush on a slow timer: one register write a second, and the console stops needing a
   * board reset to cough up what it has. */
  {
    static RegularTimerInfo s_console_flush_timer;
    s_console_flush_timer = (RegularTimerInfo){ .cb = prv_console_flush_cb };
    regular_timer_add_seconds_callback(&s_console_flush_timer);
  }

#ifdef CONFIG_TOUCH
  extern void cst816_set_tick_running(void);
  cst816_set_tick_running();
  extern void cst816_post_tick_init(void);
  cst816_post_tick_init();
#endif
  /* Turn the backlight on. init_drivers() has already run backlight_init(),
   * which leaves the duty at zero, and the light service does not drive it on
   * this board -- the button emulation that would normally raise it is skipped
   * on RISC-V. Set the level directly, the PWM equivalent of the GPIO this
   * replaced. */
  /* Hand the backlight to the light service rather than pinning it on: it
   * already knows how to hold it for backlight_get_timeout_ms() and then fade
   * out, and every button event -- which on this board is every touch gesture
   * -- comes back through light_button_pressed() to wake it again. The
   * backlight is this board's largest continuous load, so leaving it lit was
   * costing most of the battery.
   *
   * light_allow() has to come first: it defaults to false and only the
   * settings and manufacturing apps ever set it, neither of which runs here,
   * so without this the service refuses to touch the backlight at all. */
  light_allow(true);
  light_enable_interaction();

#ifdef CONFIG_TOUCH
  /* Enable touch inline rather than via system_task_add_callback(). KernelBG
   * runs at priority 1 and can be starved for tens of seconds during boot, and
   * on this board touch is also the only button input -- deferring it left the
   * GPIO0 interrupt masked (GPIO_PIN0_REG bit 13 clear) for as long as it took
   * KernelBG to drain. By here the tick is running and regular_timer_init()
   * has already run, which is all the enable path needs. */
  {
    extern void touch_set_backlight_enabled(bool enabled);
    touch_set_backlight_enabled(true);
  }
#endif

}

const struct pbl_accel *const ACCEL = POSIX_ACCEL;

const struct pbl_als *const ALS = POSIX_ALS;
