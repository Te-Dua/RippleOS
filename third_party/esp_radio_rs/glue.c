/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Glue between PebbleOS and esp-radio's BLE controller (Rust staticlib).
 *
 * esp-hal normally gets its vector table and default handlers from
 * esp-riscv-rt. PebbleOS owns mtvec instead, so the per-peripheral handler
 * names below exist only to satisfy the linker -- esp-hal's table is never
 * consulted, because our own trap vector dispatches interrupts. The one that
 * matters, RWBLE(), is defined by esp-radio itself and is called from
 * esp32c3_intr_dispatch() once the controller has claimed its line.
 */

#include <pbl/drivers/watchdog.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(CONFIG_SOC_ESP32C3)
#include "esp32c3_intr.h"
#define esp_intr_alloc  esp32c3_intr_alloc
#define esp_intr_attach esp32c3_intr_attach
#define esp_intr_enable esp32c3_intr_enable
#elif defined(CONFIG_SOC_ESP32C6)
#include "esp32c6_intr.h"
#define esp_intr_alloc  esp32c6_intr_alloc
#define esp_intr_attach esp32c6_intr_attach
#define esp_intr_enable esp32c6_intr_enable
#endif
#include <pbl/kernel/delay.h>


#include <pbl/kernel/heap.h>
#include <pbl/kernel/malloc.h>
#include <pbl/kernel/malloc.h>

#include <pbl/logging/logging.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>

#if defined(CONFIG_SOC_ESP32C3)
void AES(void);
void AES(void) {}
void APB_ADC(void);
void APB_ADC(void) {}
void APB_CTRL(void);
void APB_CTRL(void) {}
void ASSIST_DEBUG(void);
void ASSIST_DEBUG(void) {}
void BAK_PMS_VIOLATE(void);
void BAK_PMS_VIOLATE(void) {}
void BT_BB_NMI(void);
void BT_BB_NMI(void) {}
void BT_MAC(void);
void BT_MAC(void) {}
void CACHE_CORE0_ACS(void);
void CACHE_CORE0_ACS(void) {}
void CACHE_IA(void);
void CACHE_IA(void) {}
void CORE0_DRAM0_PMS(void);
void CORE0_DRAM0_PMS(void) {}
void CORE0_IRAM0_PMS(void);
void CORE0_IRAM0_PMS(void) {}
void CORE0_PIF_PMS(void);
void CORE0_PIF_PMS(void) {}
void CORE0_PIF_PMS_SIZE(void);
void CORE0_PIF_PMS_SIZE(void) {}
void DMA_APBPERI_PMS(void);
void DMA_APBPERI_PMS(void) {}
void DMA_CH0(void);
void DMA_CH0(void) {}
void DMA_CH1(void);
void DMA_CH1(void) {}
void DMA_CH2(void);
void DMA_CH2(void) {}
void EFUSE(void);
void EFUSE(void) {}
void FROM_CPU_INTR0(void);
void FROM_CPU_INTR0(void) {}
void FROM_CPU_INTR1(void);
void FROM_CPU_INTR1(void) {}
void FROM_CPU_INTR2(void);
void FROM_CPU_INTR2(void) {}
void FROM_CPU_INTR3(void);
void FROM_CPU_INTR3(void) {}
void GPIO(void);
void GPIO(void) {}
void GPIO_NMI(void);
void GPIO_NMI(void) {}
void I2C_EXT0(void);
void I2C_EXT0(void) {}
void I2C_MASTER(void);
void I2C_MASTER(void) {}
void I2S0(void);
void I2S0(void) {}
void ICACHE_PRELOAD0(void);
void ICACHE_PRELOAD0(void) {}
void ICACHE_SYNC0(void);
void ICACHE_SYNC0(void) {}
void LEDC(void);
void LEDC(void) {}
void RMT(void);
void RMT(void) {}
void RSA(void);
void RSA(void) {}
void RTC_CORE(void);
void RTC_CORE(void) {}
void RWBLE_NMI(void);
void RWBLE_NMI(void) {}
void RWBT_NMI(void);
void RWBT_NMI(void) {}
void SHA(void);
void SHA(void) {}
void SLC0(void);
void SLC0(void) {}
void SLC1(void);
void SLC1(void) {}
void SPI1(void);
void SPI1(void) {}
void SPI2(void);
void SPI2(void) {}
void SPI_MEM_REJECT_CACHE(void);
void SPI_MEM_REJECT_CACHE(void) {}
void SYSTIMER_TARGET0(void);
void SYSTIMER_TARGET0(void) {}
void SYSTIMER_TARGET1(void);
void SYSTIMER_TARGET1(void) {}
void SYSTIMER_TARGET2(void);
void SYSTIMER_TARGET2(void) {}
void TG0_T0_LEVEL(void);
void TG0_T0_LEVEL(void) {}
void TG0_WDT_LEVEL(void);
void TG0_WDT_LEVEL(void) {}
void TG1_T0_LEVEL(void);
void TG1_T0_LEVEL(void) {}
void TG1_WDT_LEVEL(void);
void TG1_WDT_LEVEL(void) {}
void TIMER1(void);
void TIMER1(void) {}
void TIMER2(void);
void TIMER2(void) {}
void TWAI0(void);
void TWAI0(void) {}
void UART0(void);
void UART0(void) {}
void UART1(void);
void UART1(void) {}
void UHCI0(void);
void UHCI0(void) {}
void USB_DEVICE(void);
void USB_DEVICE(void) {}
void WIFI_BB(void);
void WIFI_BB(void) {}
void WIFI_MAC(void);
void WIFI_MAC(void) {}
void WIFI_MAC_NMI(void);
void WIFI_MAC_NMI(void) {}
void WIFI_PWR(void);
void WIFI_PWR(void) {}

void DefaultHandler(void);
void DefaultHandler(void) {}
#elif defined(CONFIG_SOC_ESP32C6)
/*
 * A different set, and not a superset: the C6 has peripherals the C3 does not
 * (ZB_MAC, PAU, PARL_IO, the split DMA_IN/DMA_OUT channels) and lacks some the
 * C3 has. Taken from the archive's own undefined symbols rather than written
 * out by hand, so it matches whatever esp-hal's table for this part references.
 *
 * BT_MAC and LP_TIMER are deliberately absent: esp-radio defines those two
 * itself on this chip, and stubbing them here would override the real
 * handlers with no-ops. That is the mirror image of the C3, where esp-radio
 * defines RWBLE and leaves BT_BB and RWBT to be stubbed.
 */
void AES(void);
void AES(void) {}
void APB_SARADC(void);
void APB_SARADC(void) {}
void ASSIST_DEBUG(void);
void ASSIST_DEBUG(void) {}
void BLE_SEC(void);
void BLE_SEC(void) {}
void BLE_TIMER(void);
void BLE_TIMER(void) {}
void BT_BB(void);
void BT_BB(void) {}
void BT_BB_NMI(void);
void BT_BB_NMI(void) {}
void CACHE(void);
void CACHE(void) {}
void COEX(void);
void COEX(void) {}
void CPU_PERI_TIMEOUT(void);
void CPU_PERI_TIMEOUT(void) {}
void DMA_IN_CH0(void);
void DMA_IN_CH0(void) {}
void DMA_IN_CH1(void);
void DMA_IN_CH1(void) {}
void DMA_IN_CH2(void);
void DMA_IN_CH2(void) {}
void DMA_OUT_CH0(void);
void DMA_OUT_CH0(void) {}
void DMA_OUT_CH1(void);
void DMA_OUT_CH1(void) {}
void DMA_OUT_CH2(void);
void DMA_OUT_CH2(void) {}
void ECC(void);
void ECC(void) {}
void EFUSE(void);
void EFUSE(void) {}
void FROM_CPU_INTR0(void);
void FROM_CPU_INTR0(void) {}
void FROM_CPU_INTR1(void);
void FROM_CPU_INTR1(void) {}
void FROM_CPU_INTR2(void);
void FROM_CPU_INTR2(void) {}
void FROM_CPU_INTR3(void);
void FROM_CPU_INTR3(void) {}
void GPIO(void);
void GPIO(void) {}
void GPIO_NMI(void);
void GPIO_NMI(void) {}
void HP_APM_M0(void);
void HP_APM_M0(void) {}
void HP_APM_M1(void);
void HP_APM_M1(void) {}
void HP_APM_M2(void);
void HP_APM_M2(void) {}
void HP_APM_M3(void);
void HP_APM_M3(void) {}
void HP_PERI_TIMEOUT(void);
void HP_PERI_TIMEOUT(void) {}
void I2C_EXT0(void);
void I2C_EXT0(void) {}
void I2C_MASTER(void);
void I2C_MASTER(void) {}
void I2S0(void);
void I2S0(void) {}
void LEDC(void);
void LEDC(void) {}
void LP_APM0(void);
void LP_APM0(void) {}
void LP_APM_M0(void);
void LP_APM_M0(void) {}
void LP_APM_M1(void);
void LP_APM_M1(void) {}
void LP_I2C(void);
void LP_I2C(void) {}
void LP_PERI_TIMEOUT(void);
void LP_PERI_TIMEOUT(void) {}
void LP_RTC_TIMER(void);
void LP_RTC_TIMER(void) {}
void LP_UART(void);
void LP_UART(void) {}
void LP_WDT(void);
void LP_WDT(void) {}
void MCPWM0(void);
void MCPWM0(void) {}
void MODEM_PERI_TIMEOUT(void);
void MODEM_PERI_TIMEOUT(void) {}
void MSPI(void);
void MSPI(void) {}
void PARL_IO(void);
void PARL_IO(void) {}
void PAU(void);
void PAU(void) {}
void PCNT(void);
void PCNT(void) {}
void PMU(void);
void PMU(void) {}
void RMT(void);
void RMT(void) {}
void RSA(void);
void RSA(void) {}
void SHA(void);
void SHA(void) {}
void SLC0(void);
void SLC0(void) {}
void SLC1(void);
void SLC1(void) {}
void SPI2(void);
void SPI2(void) {}
void SYSTIMER_TARGET0(void);
void SYSTIMER_TARGET0(void) {}
void SYSTIMER_TARGET1(void);
void SYSTIMER_TARGET1(void) {}
void SYSTIMER_TARGET2(void);
void SYSTIMER_TARGET2(void) {}
void TG0_T0_LEVEL(void);
void TG0_T0_LEVEL(void) {}
void TG0_T1_LEVEL(void);
void TG0_T1_LEVEL(void) {}
void TG0_WDT_LEVEL(void);
void TG0_WDT_LEVEL(void) {}
void TG1_T0_LEVEL(void);
void TG1_T0_LEVEL(void) {}
void TG1_T1_LEVEL(void);
void TG1_T1_LEVEL(void) {}
void TG1_WDT_LEVEL(void);
void TG1_WDT_LEVEL(void) {}
void TRACE(void);
void TRACE(void) {}
void TWAI0(void);
void TWAI0(void) {}
void TWAI1(void);
void TWAI1(void) {}
void UART0(void);
void UART0(void) {}
void UART1(void);
void UART1(void) {}
void UHCI0(void);
void UHCI0(void) {}
void USB_DEVICE(void);
void USB_DEVICE(void) {}
void WIFI_BB(void);
void WIFI_BB(void) {}
void WIFI_MAC(void);
void WIFI_MAC(void) {}
void WIFI_MAC_NMI(void);
void WIFI_MAC_NMI(void) {}
void WIFI_PWR(void);
void WIFI_PWR(void) {}
void ZB_MAC(void);
void ZB_MAC(void) {}
#endif

/* esp-hal references these from code paths we never take. */
uint8_t _dram_data_start;

/*
 * esp-radio asks for memory through plain C names. Route them at PebbleOS's
 * kernel heap so the controller shares our allocator rather than carrying its
 * own. "internal" means DRAM-resident, which everything here already is.
 */
/* The controller does not check every allocation, so a failure here surfaces
 * later as a garbage pointer rather than an error. Verified not to fire during
 * connection setup, but worth keeping. */
static void prv_report_alloc_failure(size_t size) {
  unsigned used, freeb, max_free;
  pbl_heap_stats(pbl_malloc_heap(), &used, &freeb, &max_free);
  PBL_LOG_ERR("esp-radio: ALLOC FAILED size=%u free=%u largest=%u", (unsigned)size, freeb,
              max_free);
}

/* PROBE: record what the controller allocates, so a scheduler element can be
 * located by address for a low-perturbation hardware watchpoint. */
volatile uint32_t g_alloc_addr[48];
volatile uint16_t g_alloc_size[48];
volatile uint32_t g_alloc_n;

void *malloc_internal(size_t size);
void *malloc_internal(size_t size) {
  void *p = pbl_malloc(size);
  if (g_alloc_n < 48) {
    g_alloc_addr[g_alloc_n] = (uint32_t)p;
    g_alloc_size[g_alloc_n] = (uint16_t)size;
    g_alloc_n++;
  }
  if (p == NULL) {
    prv_report_alloc_failure(size);
  }
  return p;
}

void free_internal(void *ptr);
void free_internal(void *ptr) { pbl_free(ptr); }

void *calloc_internal(size_t n, size_t size);
void *calloc_internal(size_t n, size_t size) {
  void *p = pbl_zalloc(n * size);
  if (p == NULL) {
    prv_report_alloc_failure(n * size);
  }
  return p;
}

size_t get_free_internal_heap_size(void);
size_t get_free_internal_heap_size(void) {
  /* Report the truth. The controller sizes some of its own allocations against
   * this, and a hardcoded answer was a placeholder from bring-up. */
  unsigned used, freeb, max_free;
  pbl_heap_stats(pbl_malloc_heap(), &used, &freeb, &max_free);
  return freeb;
}

/* Raw USB Serial/JTAG write. The panic can arrive from interrupt context,
 * where PBL_LOG output never reaches the console, so bypass logging entirely. */
static void prv_raw_putc(char c) {
#if defined(CONFIG_SOC_ESP32C6)
  /* 0x6000f000 on this part, not the C3's 0x60043000. This is the panic path,
   * so a wrong base here means a crash that reports nothing. */
  volatile uint32_t *fifo = (volatile uint32_t *)0x6000F000;
  volatile uint32_t *conf = (volatile uint32_t *)0x6000F004;
#else
  volatile uint32_t *fifo = (volatile uint32_t *)0x60043000;
  volatile uint32_t *conf = (volatile uint32_t *)0x60043004;
#endif

  for (int i = 0; i < 20000; i++) {
    if (*conf & (1u << 1)) {
      break;
    }
  }
  *fifo = (uint32_t)(unsigned char)c;
  *conf = 1u;
}

static void prv_raw_puts(const char *s, size_t n) {
  for (size_t i = 0; i < n; i++) {
    prv_raw_putc(s[i]);
  }
}

#if defined(CONFIG_SOC_ESP32C6)
/*
 * The C6's controller blob calls printf; the C3's does not.
 *
 * libbtdm_app.a reports through ROM's ets_printf, which the C3 glue points at
 * the console. libble_app.a and libcoexist.a call plain printf instead, and
 * letting that resolve to picolibc drags in its stdio -- which then wants a
 * `stdout` PebbleOS never sets up, so the firmware does not link.
 *
 * Counting and discarding, rather than formatting and printing. The obvious
 * version of this -- vsnprintf into a buffer, then out through the raw USB
 * writer -- cost the radio its bring-up: the controller is chatty, and
 * prv_raw_putc() spins up to USJ_SPIN_LIMIT per character whenever no host is
 * draining the endpoint, which is the normal case. The board spent its time in
 * vfprintf and never got far enough to advertise. The count is readable over
 * JTAG, which is as much as controller chatter is worth here; route it
 * somewhere if a specific message is ever needed.
 */
volatile uint32_t g_ble_printf_calls;

int printf(const char *fmt, ...);
int printf(const char *fmt, ...) {
  (void)fmt;
  g_ble_printf_calls++;
  return 0;
}
#endif

/*
 * Where the Rust side panicked, kept across the reset that follows.
 *
 * The message below goes to the USB console, whose host handle does not
 * survive that reset, so on this board the panic location was being lost every
 * time -- a reset loop with no way to see what caused it. .noinit keeps this
 * readable over JTAG afterwards.
 */
typedef struct {
  uint32_t magic;
  uint32_t line;
  char file[64];
  /* Return addresses scraped off the panicking stack. panic_handler gets the
   * message and the line in esp-sync, which is not the interesting part --
   * what matters is who took the lock twice, and only the stack has that. */
  uint32_t trace[8];
} RustPanicRecord;

#define RUST_PANIC_MAGIC 0x52555354u /* "RUST" */

volatile RustPanicRecord g_rust_panic PBL_SECTION(".noinit");

void pebble_rust_panic_at(const char *file, size_t file_len, uint32_t line);
void pebble_rust_panic_at(const char *file, size_t file_len, uint32_t line) {
  g_rust_panic.magic = RUST_PANIC_MAGIC;
  g_rust_panic.line = line;
  {
    /* No frame pointers here, so walk words rather than frames and keep the
     * ones that look like code in the XIP window. Noisy but enough to name the
     * callers with addr2line. */
    const uint32_t *sp;
    __asm volatile("mv %0, sp" : "=r"(sp));
    uint32_t found = 0;
    for (uint32_t i = 0; i < 256u && found < 8u; i++) {
      const uint32_t w = sp[i];
      if (w >= 0x42000000u && w < 0x42200000u) {
        g_rust_panic.trace[found++] = w;
      }
    }
    for (; found < 8u; found++) {
      g_rust_panic.trace[found] = 0;
    }
  }
  {
    const size_t n = (file_len < sizeof(g_rust_panic.file) - 1u)
                         ? file_len
                         : sizeof(g_rust_panic.file) - 1u;
    for (size_t i = 0; i < n; i++) {
      g_rust_panic.file[i] = (file != NULL) ? file[i] : '?';
    }
    g_rust_panic.file[n] = '\0';
  }

  prv_raw_puts("\r\n*** RUST PANIC: ", 19);
  if (file != NULL) {
    prv_raw_puts(file, file_len);
  }
  {
    char num[12];
    int i = 0;
    uint32_t v = line;
    prv_raw_puts(" @line ", 7);
    if (v == 0) {
      num[i++] = '0';
    }
    while (v > 0 && i < (int)sizeof(num)) {
      num[i++] = (char)('0' + (v % 10));
      v /= 10;
    }
    while (i-- > 0) {
      prv_raw_putc(num[i]);
    }
  }
  prv_raw_puts("\r\n", 2);
  char buf[72];
  size_t n = file_len < sizeof(buf) - 1 ? file_len : sizeof(buf) - 1;
  /* Rust str is not NUL terminated, and the interesting part of a cargo path
   * is the tail. */
  if (file != NULL) {
    memcpy(buf, file, n);
    buf[n] = '\0';
  } else {
    buf[0] = '\0';
  }
  PBL_LOG_ERR("esp-radio panic (line %u): %s", (unsigned)line, buf);
  pbl_panic("esp-radio panicked");
}

/* ---- bring-up ------------------------------------------------------------ */

int pebble_ble_rs_init(void);
int pebble_ble_rs_hci_write(const uint8_t *buf, size_t len);
size_t pebble_ble_rs_hci_read(uint8_t *buf, size_t len);

/*
 * esp-radio's controller interrupt entries. The C3 controller uses three, not
 * one: BT_BB and RWBT alongside RWBLE. Advertising happens to survive on RWBLE
 * alone, which is why it worked for so long, but the link-layer scheduler needs
 * all three -- with the other two missing, sch_arb_env is left inconsistent and
 * r_sch_arb_event_start_isr_hack pops a NULL element off it and jumps through
 * the callback at offset 24 of address zero.
 */
#if defined(CONFIG_SOC_ESP32C3)
void RWBLE(void);
void RWBT(void);
void BT_BB(void);

#define INTMTX_BASE       0x600C2000
/* Source numbers from soc/esp32c3/interrupts.h. */
#define INTMTX_SRC_BT_BB  5
#define INTMTX_SRC_RWBT   7
#define INTMTX_SRC_RWBLE  8
#elif defined(CONFIG_SOC_ESP32C6)
/*
 * A different controller generation, not a renumbering.
 *
 * The C3's link layer raises RWBLE, RWBT and BT_BB; this part has no RWBT or
 * RWBLE at all. Its sources are BT_MAC, BT_BB, BLE_TIMER and BLE_SEC
 * (soc/esp32c6 interrupts: 4, 5, 9, 10), which is also why the blob is
 * libble_app.a rather than the C3's libbtdm_app.a.
 *
 * Of those, esp-radio defines handlers for BT_MAC and LP_TIMER and nothing
 * else, so those are the two to route. The rest are stubbed above.
 */
void BT_MAC(void);
void LP_TIMER(void);

#define INTMTX_BASE         0x60010000
#define INTMTX_SRC_BT_MAC   4
#define INTMTX_SRC_LP_TIMER 7
#endif
#define INTMTX_SRC_MAP(n) (*(volatile uint32_t *)(INTMTX_BASE + (n) * 4))
#define INTMTX_PRI(line)  (*(volatile uint32_t *)(INTMTX_BASE + 0x114 + (line) * 4))

/* Above esp32c3_intr_init()'s threshold of 1 (the comparison is strict), and
 * above the tick and I2C lines. */
#define BLE_INTR_PRIORITY 3

static void prv_raw_putc(char c);
static void prv_raw_puts(const char *s, size_t n);

#if defined(CONFIG_SOC_ESP32C3)
static void prv_rwble_thunk(void *arg) { RWBLE(); }
static void prv_rwbt_thunk(void *arg) { RWBT(); }
static void prv_bt_bb_thunk(void *arg) { BT_BB(); }
#elif defined(CONFIG_SOC_ESP32C6)
static void prv_bt_mac_thunk(void *arg) { BT_MAC(); }
static void prv_lp_timer_thunk(void *arg) { LP_TIMER(); }
#endif

/*
 * esp-radio programs the interrupt matrix itself, so each source already
 * carries the CPU line it was mapped to; bind our dispatcher onto that line.
 * A source left unmapped reads back 0 and is skipped.
 */
static int prv_attach_controller_intr(const char *name, uint32_t source,
                                      void (*handler)(void *)) {
  int line = (int)(INTMTX_SRC_MAP(source) & 0x1F);

#if defined(CONFIG_SOC_ESP32C6)
  /*
   * Always take a line of our own on this part.
   *
   * Two sources are routed here, and reusing whatever the matrix already says
   * put both of them on the same CPU line: the dispatcher holds one handler
   * per line, so the second attach overwrote the first and BT_MAC -- the
   * controller's link-layer interrupt -- was being dispatched to LP_TIMER().
   * Confirmed by reading s_slots[16] back over JTAG.
   *
   * Allocating per source gives each its own line and its own slot, and
   * esp32c6_intr_alloc() writes the matrix entry itself, so nothing depends on
   * what was there before.
   */
  line = 0;
#endif

  if (line == 0) {
    /* esp-radio only programs the matrix for RWBLE. It leaves BT_BB and RWBT
     * to esp-hal's vector table, which PebbleOS never uses because it owns
     * mtvec -- so those two have to be routed here or they are simply never
     * delivered. Both are level-triggered. */
    if (esp_intr_alloc((int)source, BLE_INTR_PRIORITY, false, handler, NULL,
                           &line) != 0) {
      PBL_LOG_ERR("esp-radio: could not allocate a line for %s", name);
      return -1;
    }
    PBL_LOG_DBG("esp-radio: %s (source %u) routed to CPU line %d", name,
                (unsigned)source, line);
    return 0;
  }

  if (esp_intr_attach(line, handler, NULL) != 0) {
    PBL_LOG_ERR("esp-radio: could not attach %s on line %d", name, line);
    return -1;
  }

  INTMTX_PRI(line) = BLE_INTR_PRIORITY;
  /* esp-radio enables the line while bringing the controller up, so an event
   * can arrive before the handler is attached -- and esp32c3_intr_dispatch()
   * masks lines it finds unclaimed. Re-enable now that the handler is in place,
   * or the very first interrupt silently disables that source for good. */
  esp_intr_enable(line);

  PBL_LOG_DBG("esp-radio: %s (source %u) on CPU line %d", name, (unsigned)source, line);
  return 0;
}

/*
 * Bring the controller up and route its link-layer interrupt. Called by the
 * NimBLE transport from ble_transport_ll_init(); everything above HCI now
 * belongs to the host.
 */
int esp_ble_controller_start(void) {
  const int rs_rc = pebble_ble_rs_init();
  // esp_hal::init() has just re-armed the super watchdog, see the SoC startup,
  // and stopped the RTC watchdog the task watchdog feeds.
  extern void esp32_super_wdt_disable(void);
  esp32_super_wdt_disable();
  watchdog_start();
  if (rs_rc != 0) {
    PBL_LOG_ERR("esp-radio: controller init failed");
    return -1;
  }

#if defined(CONFIG_SOC_ESP32C3)
  /*
   * Only route what the controller actually asked for.
   *
   * esp-radio registers controller ISRs by number: 5 covers RWBT and BT_BB
   * together, 8 is RWBLE, and each is enabled only when its handler is
   * registered. On this configuration the controller registers 8 alone -- 5 and
   * 7 read back unmapped -- so RWBT() and BT_BB() would dispatch ISR_INTERRUPT_5,
   * which was never set. Routing and enabling them anyway means delivering
   * interrupts nothing is prepared to service.
   */
  if (prv_attach_controller_intr("RWBLE", INTMTX_SRC_RWBLE, prv_rwble_thunk) != 0) {
    return -1;
  }

  if (INTMTX_SRC_MAP(INTMTX_SRC_BT_BB) != 0 || INTMTX_SRC_MAP(INTMTX_SRC_RWBT) != 0) {
    /* The controller registered ISR 5 after all; esp-hal will have routed both
     * sources itself and they need binding to our dispatcher. */
    (void)prv_attach_controller_intr("BT_BB", INTMTX_SRC_BT_BB, prv_bt_bb_thunk);
    (void)prv_attach_controller_intr("RWBT", INTMTX_SRC_RWBT, prv_rwbt_thunk);
  }
#elif defined(CONFIG_SOC_ESP32C6)
  /*
   * Route only the two sources esp-radio defines handlers for. Routing one it
   * did not register for would deliver an interrupt with nothing prepared to
   * service it, which on the C3 showed up as a dispatch of an ISR number that
   * was never set.
   */
  if (prv_attach_controller_intr("BT_MAC", INTMTX_SRC_BT_MAC, prv_bt_mac_thunk) != 0) {
    return -1;
  }
  (void)prv_attach_controller_intr("LP_TIMER", INTMTX_SRC_LP_TIMER, prv_lp_timer_thunk);
#endif
  return 0;
}
