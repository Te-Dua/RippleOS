/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * NimBLE HCI transport for the ESP32-C3.
 *
 * The controller is Espressif's prebuilt blob, driven by esp-radio (Rust) in
 * third_party/esp_radio_rs. Its C API is three calls: bring-up, write one HCI
 * packet, read one HCI packet. Unlike the SF32LB52 transport there is no shared
 * ring buffer and no RX interrupt we can hang a semaphore on from here, so the
 * receive side polls.
 *
 * Two consequences of that API shape drive the design:
 *
 *  - pebble_ble_rs_hci_read() returns exactly one complete H4 packet per call,
 *    so the hci_h4 reassembly state machine is unnecessary. We dispatch on the
 *    type byte directly.
 *
 *  - Backpressure: when the ACL pool is empty the RX task blocks on a
 *    semaphore until the host frees a buffer (same pattern as
 *    hci_sf32lb52.c). While blocked, we stop reading from the controller;
 *    its internal buffers fill and the link layer slows down.
 */

#include <kernel/pebble_tasks.h>
#include <pbl/kernel/delay.h>
#include <pbl/logging/logging.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>

// NOTE: transport.h needs os_mbuf.h to be included first
// clang-format off
#include <os/os_mbuf.h>
// clang-format on
#include <nimble/hci_common.h>
#include <nimble/transport.h>
#include <nimble/transport/hci_h4.h>
#include <nimble/transport_impl.h>

#include "pbl/kernel/sem.h"
#include "pbl/kernel/thread.h"

#include <string.h>

/* Semaphore signalled when the host frees an ACL buffer back to the pool.
 * Used to block the RX task instead of dropping packets. */
static struct pbl_sem s_acl_pool_avail;

/* Given by esp-radio when it queues a packet for us. */
static struct pbl_sem s_rx_ready;

/* esp-radio's C API (third_party/esp_radio_rs/crate/src/lib.rs). */
int pebble_ble_rs_hci_write(const uint8_t *buf, size_t len);
size_t pebble_ble_rs_hci_read(uint8_t *buf, size_t len);
void pebble_ble_rs_hci_set_rx_notify(void (*cb)(void));
/* Controller bring-up plus link-layer interrupt routing (glue.c). */
int esp_ble_controller_start(void);

/*
 * Big enough for any packet the controller can hand back: an event is at most
 * 2 + 255, an ACL packet 4 + BLE_TRANSPORT_ACL_SIZE, each plus the H4 type
 * byte. This matters more than it looks -- esp-radio's read_next() copies the
 * whole packet in without checking the destination length, so an undersized
 * buffer here is a stack smash rather than a truncated read.
 */
#define RX_BUF_SIZE 320

/*
 * Largest frame we send: H4 type + struct ble_hci_cmd (3) + 255 bytes of
 * parameters.
 */
#define TX_BUF_SIZE 260

/* Poll interval until the controller has produced its first packet. Before
 * then the read cannot arm the rx notify, so the task has to look. */
#define RX_POLL_MS 1

/* Longest wait for the rx notify once it is armed; only a backstop, a packet
 * normally wakes the task straight away. */
#define RX_NOTIFY_TIMEOUT_MS 1000

static uint32_t s_dropped_evt;

static void prv_handle_evt(const uint8_t *pkt, size_t len) {
  /* pkt[0] is the H4 type; the event itself is code, param-len, params. */
  const uint8_t *evt = &pkt[1];
  const size_t evt_len = len - 1;
  bool discardable;
  void *buf;

  if (evt_len < 2) {
    PBL_LOG_ERR("Runt HCI event, %u bytes", (unsigned)evt_len);
    return;
  }

  /* Legacy advertising reports may be dropped when the discardable pool is
   * empty; everything else must not be. Same rule as hci_h4.c. */
  discardable = (evt[0] == BLE_HCI_EVCODE_LE_META) && (evt_len >= 3) &&
                (evt[2] == BLE_HCI_LE_SUBEV_ADV_RPT);

  if (evt_len > MYNEWT_VAL(BLE_TRANSPORT_EVT_SIZE)) {
    /* Would overrun the pool block. Never expected -- we do not scan -- but
     * silently corrupting the heap is not an acceptable alternative. */
    PBL_LOG_ERR("HCI event too large: %u > %u", (unsigned)evt_len,
                (unsigned)MYNEWT_VAL(BLE_TRANSPORT_EVT_SIZE));
    return;
  }

  buf = ble_transport_alloc_evt(discardable ? 1 : 0);
  if (buf == NULL) {
    s_dropped_evt++;
    if (!discardable) {
      PBL_LOG_ERR("No event buffer, dropped a non-discardable event (%"PRIu32" total)",
                  s_dropped_evt);
    }
    return;
  }

  memcpy(buf, evt, evt_len);
  if (ble_transport_to_hs_evt(buf) != 0) {
    PBL_LOG_ERR("Host rejected HCI event");
  }
}

/* Callback installed on the ACL mempool: signals s_acl_pool_avail when the
 * host returns a buffer, waking the RX task if it is blocked. */
static os_error_t prv_acl_put_signal(struct os_mempool_ext *mpe, void *data, void *arg) {
  os_error_t err = os_memblock_put_from_cb(&mpe->mpe_mp, data);
  pbl_sem_give(&s_acl_pool_avail);
  return err;
}

static void prv_handle_acl(const uint8_t *pkt, size_t len) {
  struct os_mbuf *om;

  if (len < 5) {
    PBL_LOG_ERR("Runt HCI ACL packet, %u bytes", (unsigned)len);
    return;
  }

  om = ble_transport_alloc_acl_from_ll();
  if (om == NULL) {
    /* Block until the host frees a buffer. While we wait, we stop reading
     * from the controller, its internal buffers fill, and the link layer
     * slows down — indirect backpressure. */
    do {
      (void)pbl_sem_take(&s_acl_pool_avail, PBL_MSEC(100));
      om = ble_transport_alloc_acl_from_ll();
    } while (om == NULL);
  }

  if (os_mbuf_append(om, &pkt[1], len - 1) != 0) {
    PBL_LOG_ERR("ACL packet did not fit its mbuf");
    os_mbuf_free_chain(om);
    return;
  }

  if (ble_transport_to_hs_acl(om) != 0) {
    PBL_LOG_ERR("Host rejected ACL packet");
  }
}

static void prv_rx_notify(void) {
  pbl_sem_give(&s_rx_ready);
}

static void prv_hci_task_main(void *unused) {
  static uint8_t rx_buf[RX_BUF_SIZE];
  bool armed = false;

  while (true) {
    size_t len = pebble_ble_rs_hci_read(rx_buf, sizeof(rx_buf));

    if (len == 0) {
      // Polling every tick kept the CPU from ever idling for more than a few
      // ms, so once the controller is up the task waits to be told.
      if (armed) {
        (void)pbl_sem_take(&s_rx_ready, PBL_MSEC(RX_NOTIFY_TIMEOUT_MS));
      } else {
        pbl_sleep_ms(RX_POLL_MS);
      }
      continue;
    }
    armed = true;


    switch (rx_buf[0]) {
      case HCI_H4_EVT:
        prv_handle_evt(rx_buf, len);
        break;
      case HCI_H4_ACL:
        prv_handle_acl(rx_buf, len);
        break;
      default:
        PBL_LOG_ERR("Unexpected H4 packet type 0x%02x from controller", rx_buf[0]);
        break;
    }
  }
}

void ble_transport_ll_init(void) {
  /*
   * The controller is deliberately NOT started here. bt_driver_init() runs from
   * main() long before launcher_main_loop() switches the CPU to the PLL and
   * starts the SYSTIMER tick, and esp-radio refuses to start below 80 MHz and
   * needs a running scheduler. esp_ble_controller_start() is called from
   * launcher_main_loop() instead, immediately before bt_ctl_init().
   *
   * Starting the RX task now is safe: esp-radio's read returns 0 until the
   * connector exists, so the task simply idles until then.
   */

  /* Install a put-callback on the ACL mempool so we wake up when the host
   * frees a buffer. Same pattern as hci_sf32lb52.c. */
  pbl_sem_init(&s_acl_pool_avail, 0, 1);
  pbl_sem_init(&s_rx_ready, 0, 1);
  pebble_ble_rs_hci_set_rx_notify(prv_rx_notify);
  ble_transport_register_put_acl_from_ll_cb(prv_acl_put_signal);

  // The kernel no longer allocates threads or their stacks, so the transport owns them.
  static struct pbl_thread s_hci_thread;
  PBL_THREAD_STACK_DEFINE(s_hci_stack, 1024);
  struct pbl_thread_attr attr = {
      .name = "NimbleHCI",
      .entry = prv_hci_task_main,
      .prio = PBL_PRIO_IDLE + 3,
      .privileged = true,
      .stack = s_hci_stack,
      .stack_size = sizeof(s_hci_stack),
  };

  PBL_ASSERTN(pbl_thread_create(&s_hci_thread, &attr) == 0);
  pebble_task_register(PebbleTask_BTHCI, &s_hci_thread);
}

int ble_transport_to_ll_cmd_impl(void *buf) {
  struct ble_hci_cmd *cmd = buf;
  uint8_t frame[TX_BUF_SIZE];
  size_t len = sizeof(*cmd) + cmd->length;
  int err = 0;

  if (len + 1 > sizeof(frame)) {
    PBL_LOG_ERR("HCI command too long: %u", (unsigned)len);
    err = BLE_ERR_MEM_CAPACITY;
    goto exit;
  }

  /* One write per packet: esp-radio's writer has no notion of framing, so a
   * partial frame from a preempted caller would desynchronise the controller. */
  frame[0] = HCI_H4_CMD;
  memcpy(&frame[1], cmd, len);


  if (pebble_ble_rs_hci_write(frame, len + 1) != 0) {
    PBL_LOG_ERR("Failed to write HCI command");
    err = BLE_ERR_MEM_CAPACITY;
  }

exit:
  ble_transport_free(buf);

  return err;
}

int ble_transport_to_ll_acl_impl(struct os_mbuf *om) {
  uint8_t frame[TX_BUF_SIZE];
  size_t len = 1;
  struct os_mbuf *x;
  int err = 0;

  frame[0] = HCI_H4_ACL;

  for (x = om; x != NULL; x = SLIST_NEXT(x, om_next)) {
    if (len + x->om_len > sizeof(frame)) {
      PBL_LOG_ERR("ACL packet too long for the TX frame buffer");
      err = BLE_ERR_MEM_CAPACITY;
      goto exit;
    }
    memcpy(&frame[len], x->om_data, x->om_len);
    len += x->om_len;
  }

  if (pebble_ble_rs_hci_write(frame, len) != 0) {
    PBL_LOG_ERR("Failed to write HCI ACL packet");
    err = BLE_ERR_MEM_CAPACITY;
  }

exit:
  os_mbuf_free_chain(om);

  return err;
}

int ble_transport_to_ll_iso_impl(struct os_mbuf *om) {
  /* ISO is not configured for this port. */
  os_mbuf_free_chain(om);
  return 0;
}
