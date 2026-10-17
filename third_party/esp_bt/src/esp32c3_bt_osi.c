/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * The OS services the prebuilt BLE controller calls back into.
 *
 * Most entries are thin forwards onto FreeRTOS and the kernel heap. The rest
 * fall into three groups, all inert here:
 *   - modem sleep: disabled (sleep_mode = ESP_BT_SLEEP_MODE_NONE), so the
 *     controller never calls them;
 *   - Wi-Fi coexistence: there is no Wi-Fi in this build;
 *   - MAC/BB power-down retention: needs the backup-DMA path this port lacks.
 *
 * Entries IDF itself leaves NULL are left NULL, in the same positions.
 */

#include "esp32c3_bt_osi.h"

/* Feature macros: prv_rom_table_ready() must patch exactly the ROM tables for
 * the features this build declares. Without this the #ifdefs silently vanish. */
#include "sdkconfig.h"

#include <stdlib.h>
#include <string.h>

#include "esp32c3_intr.h"

#include "kernel/pbl_malloc.h"
#include "pbl/mcu/interrupts.h"
#include <pbl/logging/logging.h>
#include "system/passert.h"

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

/* SYSTIMER unit 0, free-running at 16 MHz from ROM boot. Same source the RTC
 * driver uses; see drivers/rtc/esp32c3.c. */
#define SYSTIMER_BASE           0x60023000
#define SYSTIMER_UNIT0_OP       (*(volatile uint32_t *)(SYSTIMER_BASE + 0x04))
#define SYSTIMER_UNIT0_VALUE_HI (*(volatile uint32_t *)(SYSTIMER_BASE + 0x40))
#define SYSTIMER_UNIT0_VALUE_LO (*(volatile uint32_t *)(SYSTIMER_BASE + 0x44))
#define SYSTIMER_HZ             16000000ULL

/* eFuse block 1 holds the factory MAC. */
#define EFUSE_BASE      0x60008800
#define EFUSE_RD_MAC_0  (*(volatile uint32_t *)(EFUSE_BASE + 0x044))
#define EFUSE_RD_MAC_1  (*(volatile uint32_t *)(EFUSE_BASE + 0x048))

#define RNG_DATA_REG (*(volatile uint32_t *)0x600260B0)

static uint32_t s_intr_nesting;


/* ---- interrupts ---------------------------------------------------------- */

/*
 * The controller passes a peripheral source number and expects a handle back.
 * We hand out the CPU line as the handle, biased by one so that zero is never
 * a valid handle.
 */
int s_ble_line = -1;

static int prv_interrupt_alloc(int cpu_id, int source, intr_handler_t handler, void *arg,
                               void **ret_handle) {
  int line;

  /* Level-triggered, above the tick and the I2C/GPIO lines. This does not
   * pre-empt them -- every ISR here runs with MIE clear -- it only wins when
   * several lines are pending at once. */
  PBL_LOG_DBG("BLE osi: interrupt_alloc source %d", source);
  if (esp32c3_intr_alloc(source, 3 /* priority */, false /* level */, handler, arg, &line) != 0) {
    return -1;
  }

  s_ble_line = line;
  if (ret_handle != NULL) {
    *ret_handle = (void *)(uintptr_t)(line + 1);
  }
  return 0;
}

static int prv_interrupt_free(void *handle) {
  esp32c3_intr_free((int)(uintptr_t)handle - 1);
  return 0;
}

static int prv_interrupt_enable(void *handle) {
  esp32c3_intr_enable((int)(uintptr_t)handle - 1);
  return 0;
}

static int prv_interrupt_disable(void *handle) {
  esp32c3_intr_disable((int)(uintptr_t)handle - 1);
  return 0;
}

/*
 * Called in matched pairs from controller code that may already be inside an
 * ISR, so this cannot use the FreeRTOS critical-section helpers (they assert
 * against ISR context). Manipulate mstatus.MIE directly with a nesting count.
 */
static void prv_global_intr_disable(void) {
  portDISABLE_INTERRUPTS();
  s_intr_nesting++;
}

static void prv_global_intr_restore(void) {
  if (s_intr_nesting > 0 && --s_intr_nesting == 0) {
    /*
     * Must go through portENABLE_INTERRUPTS, not a bare csrsi. On this port a
     * yield requested from inside a critical section -- which is exactly what
     * xTaskCreate() does when the new task outranks the caller -- only sets
     * xPendingYield; portENABLE_INTERRUPTS is what drains it. Re-enabling
     * interrupts by hand leaves the yield pending forever, so the controller
     * task the LL just created never gets scheduled and the LL then asserts.
     */
    portENABLE_INTERRUPTS();
  }
}

/* ---- scheduling ---------------------------------------------------------- */

static void prv_task_yield(void) { taskYIELD(); }

static void prv_task_yield_from_isr(void) {
  extern volatile int xPendingYield;
  xPendingYield = 1;
}

static bool prv_is_in_isr(void) { return mcu_state_is_isr(); }

void *g_bt_task_handle;

static int prv_task_create(void *task_func, const char *name, uint32_t stack_depth, void *param,
                           uint32_t prio, void *task_handle, uint32_t core_id) {
  (void)core_id; /* unicore part */


  /* stack_depth is bytes; xTaskCreate wants words. */
  BaseType_t rc = xTaskCreate((TaskFunction_t)task_func, name, stack_depth / sizeof(StackType_t),
                              param, prio, (TaskHandle_t *)task_handle);
  if (rc == pdPASS && task_handle != NULL) {
    g_bt_task_handle = *(void **)task_handle;
  }
  PBL_LOG_DBG("BLE osi: task_create '%s' prio %u -> %s", name, (unsigned)prio,
              rc == pdPASS ? "ok" : "FAILED");
  return rc == pdPASS ? 1 : 0;
}

static void prv_task_delete(void *task_handle) { vTaskDelete((TaskHandle_t)task_handle); }

/* ---- semaphores, mutexes, queues ---------------------------------------- */

static void *prv_semphr_create(uint32_t max, uint32_t init) {
  return (void *)xSemaphoreCreateCounting(max, init);
}

static void prv_semphr_delete(void *semphr) { vSemaphoreDelete((SemaphoreHandle_t)semphr); }

static int prv_semphr_take(void *semphr, uint32_t block_time_ms) {
  TickType_t ticks =
      (block_time_ms == UINT32_MAX) ? portMAX_DELAY : pdMS_TO_TICKS(block_time_ms);
  return xSemaphoreTake((SemaphoreHandle_t)semphr, ticks) == pdTRUE ? 1 : 0;
}

static int prv_semphr_give(void *semphr) {
  return xSemaphoreGive((SemaphoreHandle_t)semphr) == pdTRUE ? 1 : 0;
}

static int prv_semphr_take_from_isr(void *semphr, void *hptw) {
  return xSemaphoreTakeFromISR((SemaphoreHandle_t)semphr, (BaseType_t *)hptw) == pdTRUE ? 1 : 0;
}

static int prv_semphr_give_from_isr(void *semphr, void *hptw) {
  return xSemaphoreGiveFromISR((SemaphoreHandle_t)semphr, (BaseType_t *)hptw) == pdTRUE ? 1 : 0;
}

/* PebbleOS builds FreeRTOS with configUSE_MUTEXES=0 -- it uses its own
 * light_mutex -- so a binary counting semaphore stands in. The controller
 * only ever takes these non-recursively, but note there is no priority
 * inheritance, so a low-priority holder cannot boost. */
static void *prv_mutex_create(void) { return (void *)xSemaphoreCreateCounting(1, 1); }

static void prv_mutex_delete(void *mutex) { vSemaphoreDelete((SemaphoreHandle_t)mutex); }

static int prv_mutex_lock(void *mutex) {
  return xSemaphoreTake((SemaphoreHandle_t)mutex, portMAX_DELAY) == pdTRUE ? 0 : -1;
}

static int prv_mutex_unlock(void *mutex) {
  return xSemaphoreGive((SemaphoreHandle_t)mutex) == pdTRUE ? 0 : -1;
}

static void *prv_queue_create(uint32_t queue_len, uint32_t item_size) {
  return (void *)xQueueCreate(queue_len, item_size);
}

static void prv_queue_delete(void *queue) { vQueueDelete((QueueHandle_t)queue); }

static int prv_queue_send(void *queue, void *item, uint32_t block_time_ms) {
  TickType_t ticks =
      (block_time_ms == UINT32_MAX) ? portMAX_DELAY : pdMS_TO_TICKS(block_time_ms);
  return xQueueSend((QueueHandle_t)queue, item, ticks) == pdTRUE ? 1 : 0;
}

static int prv_queue_send_from_isr(void *queue, void *item, void *hptw) {
  return xQueueSendFromISR((QueueHandle_t)queue, item, (BaseType_t *)hptw) == pdTRUE ? 1 : 0;
}

static int prv_queue_recv(void *queue, void *item, uint32_t block_time_ms) {
  TickType_t ticks =
      (block_time_ms == UINT32_MAX) ? portMAX_DELAY : pdMS_TO_TICKS(block_time_ms);
  return xQueueReceive((QueueHandle_t)queue, item, ticks) == pdTRUE ? 1 : 0;
}

static int prv_queue_recv_from_isr(void *queue, void *item, void *hptw) {
  return xQueueReceiveFromISR((QueueHandle_t)queue, item, (BaseType_t *)hptw) == pdTRUE ? 1 : 0;
}

/* ---- memory -------------------------------------------------------------- */

/* All ESP32-C3 RAM is internal, so both allocators are the kernel heap. */
static void *prv_malloc(size_t size) {
  void *p = kernel_malloc(size);
  if (p == NULL) {
    PBL_LOG_ERR("BLE osi: malloc(%u) FAILED", (unsigned)size);
  }
  return p;
}
static void prv_free(void *p) { kernel_free(p); }

/* ---- misc ---------------------------------------------------------------- */

static int prv_read_efuse_mac(uint8_t mac[6]) {
  uint32_t lo = EFUSE_RD_MAC_0;
  uint32_t hi = EFUSE_RD_MAC_1;

  /* Stored little-endian across the two words, MSB first in the array. */
  mac[0] = (uint8_t)(hi >> 8);
  mac[1] = (uint8_t)(hi >> 0);
  mac[2] = (uint8_t)(lo >> 24);
  mac[3] = (uint8_t)(lo >> 16);
  mac[4] = (uint8_t)(lo >> 8);
  mac[5] = (uint8_t)(lo >> 0);

  /* eFuse holds the *base* MAC. The Bluetooth interface address is base + 2,
   * the same derivation ESP-IDF's ESP_MAC_BT and esp-radio's
   * InterfaceMacAddress::Bluetooth both apply. Returning the base address here
   * gave us BD_ADDR ...b8 where both references report ...ba. */
  for (int i = 5; i >= 0; i--) {
    uint16_t v = (uint16_t)mac[i] + ((i == 5) ? 2u : 0u);
    mac[i] = (uint8_t)v;
    if (v <= 0xFF) {
      break;
    }
  }
  return 0;
}

static void prv_srand(unsigned int seed) { (void)seed; /* hardware RNG */ }

static int prv_rand(void) { return (int)RNG_DATA_REG; }

static void prv_ets_delay_us(uint32_t us) {
  pbl_busy_wait_us(us);
}

static int64_t prv_get_time_us(void) {
  SYSTIMER_UNIT0_OP = (1u << 30); /* latch */
  for (int i = 0; i < 1000 && !(SYSTIMER_UNIT0_OP & (1u << 29)); i++) {
  }
  uint64_t ticks = ((uint64_t)SYSTIMER_UNIT0_VALUE_HI << 32) | SYSTIMER_UNIT0_VALUE_LO;
  return (int64_t)(ticks / (SYSTIMER_HZ / 1000000ULL));
}

static void prv_assert(void) {
  /* Report the controller's own call site, not ours. */
  void *caller = __builtin_return_address(0);
  /* The controller prints the failing file/line through ets_printf just before
   * this; see the putc redirect in esp32c3_bt_ctrl.c. */
  PBL_LOG_ERR("BLE controller assertion, called from %p", caller);
  PBL_CROAK("BLE controller assertion");
}

/*
 * Low-power-clock <-> half-microsecond conversions. These are NOT sleep-only:
 * the link layer uses them for ordinary timing, so stubbing them out silently
 * corrupts every schedule the controller makes. Maths copied from IDF v5.4.4
 * bt.c (btdm_lpcycles_2_hus / btdm_hus_2_lpcycles).
 *
 * With the low-power clock driven from the main crystal, IDF sets
 * btdm_lpcycle_us_frac = RTC_CLK_CAL_FRACT and btdm_lpcycle_us = 1 << that.
 */
#define BTDM_LPCYCLE_US_FRAC 19 /* RTC_CLK_CAL_FRACT */
#define BTDM_LPCYCLE_US      (1u << BTDM_LPCYCLE_US_FRAC)

static uint32_t prv_lpcycles_2_hus(uint32_t cycles, uint32_t *error_corr) {
  uint64_t local_error_corr = (error_corr == NULL) ? 0 : (uint64_t)(*error_corr);
  uint64_t res = (uint64_t)BTDM_LPCYCLE_US * cycles * 2;

  local_error_corr += res;
  res = local_error_corr >> BTDM_LPCYCLE_US_FRAC;
  local_error_corr -= (res << BTDM_LPCYCLE_US_FRAC);
  if (error_corr != NULL) {
    *error_corr = (uint32_t)local_error_corr;
  }
  return (uint32_t)res;
}

static uint32_t prv_hus_2_lpcycles(uint32_t hus) {
  uint64_t cycles = ((uint64_t)hus << BTDM_LPCYCLE_US_FRAC) / BTDM_LPCYCLE_US;
  cycles >>= 1;
  return (uint32_t)cycles;
}
static bool prv_sleep_check_duration(int32_t *slot_cnt) {
  (void)slot_cnt;
  return false;
}
static void prv_sleep_enter_phase1(uint32_t lpcycles) { (void)lpcycles; }
static void prv_noop(void) {}

/*
 * Called by the controller once the ROM function tables exist. This is not a
 * notification -- it is where the host installs the implementations for every
 * feature that is enabled, patching the ROM dispatch tables. Skipping it leaves
 * those tables empty, and the controller then never starts its task or claims
 * its interrupt; init stalls and enable waits forever on a semaphore.
 *
 * The set of resets must match the features declared in sdkconfig.h, exactly as
 * btdm_funcs_table_ready_wrapper() does in ESP-IDF's bt.c.
 */
extern void ble_base_funcs_reset(void);
extern void ble_42_adv_funcs_reset(void);
extern void ble_ext_adv_funcs_reset(void);
extern void ble_dtm_funcs_reset(void);
extern void ble_scan_funcs_reset(void);
extern void ble_ext_scan_funcs_reset(void);
extern void ble_enc_funcs_reset(void);
extern void ble_init_funcs_reset(void);
extern void ble_con_funcs_reset(void);

static void prv_rom_table_ready(void) {
  ble_base_funcs_reset();

#ifdef CONFIG_BT_CTRL_BLE_ADV
  ble_42_adv_funcs_reset();
#ifdef CONFIG_BT_BLE_50_FEATURES_SUPPORTED
  ble_ext_adv_funcs_reset();
#endif
#endif

#ifdef CONFIG_BT_CTRL_DTM_ENABLE
  ble_dtm_funcs_reset();
#endif

#ifdef CONFIG_BT_CTRL_BLE_SCAN
  ble_scan_funcs_reset();
#ifdef CONFIG_BT_BLE_50_FEATURES_SUPPORTED
  ble_ext_scan_funcs_reset();
#endif
#endif

#ifdef CONFIG_BT_CTRL_BLE_SECURITY_ENABLE
  ble_enc_funcs_reset();
#endif

#ifdef CONFIG_BT_CTRL_BLE_MASTER
  ble_init_funcs_reset();
  ble_con_funcs_reset();
#endif

}
static void prv_hw_power(void) {}
static void prv_backup_dma_copy(uint32_t reg, uint32_t mem_addr, uint32_t num, bool to_rem) {}

/* No Wi-Fi, so nothing to coexist with. */
static void prv_coex_wifi_sleep_set(bool sleep) { (void)sleep; }
static int prv_coex_schm_register_btdm_callback(void *callback) {
  (void)callback;
  return 0;
}
static void prv_coex_schm_status_bit(uint32_t type, uint32_t status) {}
static uint32_t prv_coex_schm_interval_get(void) { return 0; }
/* IDF returns 1 with coexistence compiled out, not 0. */
static uint8_t prv_coex_schm_curr_period_get(void) { return 1; }
static void *prv_coex_schm_curr_phase_get(void) { return NULL; }
/*
 * esp-radio -- the bare-metal reference, i.e. our situation rather than IDF's --
 * performs the wakeup unconditionally here and clears the requesting flag in
 * the paired _end callback. IDF skips both when modem sleep is disabled, but
 * IDF also brings the controller up through its own power management. Stubbing
 * the pair out left the controller believing a wakeup it asked for never
 * completed.
 */
extern void btdm_wakeup_request(void);
extern void btdm_in_wakeup_requesting_set(bool set);

static bool prv_coex_bt_wakeup_request(void) {
  btdm_wakeup_request();
  return true;
}

static void prv_coex_bt_wakeup_request_end(void) { btdm_in_wakeup_requesting_set(false); }

const struct osi_funcs_t g_esp32c3_osi_funcs = {
    ._magic = OSI_MAGIC_VALUE,
    ._version = OSI_VERSION,
    ._interrupt_alloc = prv_interrupt_alloc,
    ._interrupt_free = prv_interrupt_free,
    ._interrupt_handler_set_rsv = NULL, /* NULL in IDF too */
    ._global_intr_disable = prv_global_intr_disable,
    ._global_intr_restore = prv_global_intr_restore,
    ._task_yield = prv_task_yield,
    ._task_yield_from_isr = prv_task_yield_from_isr,
    ._semphr_create = prv_semphr_create,
    ._semphr_delete = prv_semphr_delete,
    ._semphr_take_from_isr = prv_semphr_take_from_isr,
    ._semphr_give_from_isr = prv_semphr_give_from_isr,
    ._semphr_take = prv_semphr_take,
    ._semphr_give = prv_semphr_give,
    ._mutex_create = prv_mutex_create,
    ._mutex_delete = prv_mutex_delete,
    ._mutex_lock = prv_mutex_lock,
    ._mutex_unlock = prv_mutex_unlock,
    ._queue_create = prv_queue_create,
    ._queue_delete = prv_queue_delete,
    ._queue_send = prv_queue_send,
    ._queue_send_from_isr = prv_queue_send_from_isr,
    ._queue_recv = prv_queue_recv,
    ._queue_recv_from_isr = prv_queue_recv_from_isr,
    ._task_create = prv_task_create,
    ._task_delete = prv_task_delete,
    ._is_in_isr = prv_is_in_isr,
    ._cause_sw_intr_to_core = NULL, /* NULL in IDF too (unicore) */
    ._malloc = prv_malloc,
    ._malloc_internal = prv_malloc,
    ._free = prv_free,
    ._read_efuse_mac = prv_read_efuse_mac,
    ._srand = prv_srand,
    ._rand = prv_rand,
    ._btdm_lpcycles_2_hus = prv_lpcycles_2_hus,
    ._btdm_hus_2_lpcycles = prv_hus_2_lpcycles,
    ._btdm_sleep_check_duration = prv_sleep_check_duration,
    ._btdm_sleep_enter_phase1 = prv_sleep_enter_phase1,
    ._btdm_sleep_enter_phase2 = prv_noop,
    ._btdm_sleep_exit_phase1 = NULL, /* NULL in IDF too */
    ._btdm_sleep_exit_phase2 = NULL, /* NULL in IDF too */
    ._btdm_sleep_exit_phase3 = prv_noop,
    ._coex_wifi_sleep_set = prv_coex_wifi_sleep_set,
    ._coex_core_ble_conn_dyn_prio_get = NULL, /* NULL in IDF too */
    ._coex_schm_register_btdm_callback = prv_coex_schm_register_btdm_callback,
    ._coex_schm_status_bit_set = prv_coex_schm_status_bit,
    ._coex_schm_status_bit_clear = prv_coex_schm_status_bit,
    ._coex_schm_interval_get = prv_coex_schm_interval_get,
    ._coex_schm_curr_period_get = prv_coex_schm_curr_period_get,
    ._coex_schm_curr_phase_get = prv_coex_schm_curr_phase_get,
    ._interrupt_enable = prv_interrupt_enable,
    ._interrupt_disable = prv_interrupt_disable,
    ._esp_hw_power_down = prv_hw_power,
    ._esp_hw_power_up = prv_hw_power,
    ._ets_backup_dma_copy = prv_backup_dma_copy,
    ._ets_delay_us = prv_ets_delay_us,
    ._btdm_rom_table_ready = prv_rom_table_ready,
    ._coex_bt_wakeup_request = prv_coex_bt_wakeup_request,
    ._coex_bt_wakeup_request_end = prv_coex_bt_wakeup_request_end,
    ._get_time_us = prv_get_time_us,
    ._assert = prv_assert,
};
