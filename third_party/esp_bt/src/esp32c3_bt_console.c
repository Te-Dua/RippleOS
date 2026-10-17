/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Console commands for bringing the BLE radio up by hand.
 *
 * These drive the controller directly over VHCI with hand-built HCI packets,
 * with no host stack in the way, so a failure can only be the clocks, the PHY,
 * the OSI table or the interrupt routing. Once NimBLE sits on top this becomes
 * a debugging aid rather than the main path.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"

#include "esp32c3_bt_ctrl.h"
#include "esp32c3_intr.h"

#include "console/prompt.h"
#include <pbl/kernel/delay.h>
#include <pbl/logging/logging.h>

/* VHCI, exported by libbtdm_app.a. Packets are complete H4 frames. */
typedef struct {
  void (*notify_host_send_available)(void);
  int (*notify_host_recv)(uint8_t *data, uint16_t len);
} vhci_host_callback_t;

extern bool API_vhci_host_check_send_available(void);
extern void API_vhci_host_send_packet(uint8_t *data, uint16_t len);
extern int API_vhci_host_register_callback(const vhci_host_callback_t *callback);

#define H4_TYPE_CMD 0x01
#define H4_TYPE_EVT 0x04

#define HCI_OP_RESET                  0x0C03
#define HCI_OP_LE_SET_ADV_PARAMS      0x2006
#define HCI_OP_LE_SET_ADV_DATA        0x2008
#define HCI_OP_LE_SET_ADV_ENABLE      0x200A
#define HCI_OP_LE_READ_LOCAL_FEATURES 0x2003
#define HCI_OP_READ_BD_ADDR           0x1009
#define HCI_OP_LE_READ_ADV_TX_POWER   0x2007

static volatile bool s_evt_seen;

static void prv_notify_host_send_available(void) {}

static int prv_notify_host_recv(uint8_t *data, uint16_t len) {
  char line[3 * 24 + 1];
  size_t n = 0;

  for (uint16_t i = 0; i < len && n + 3 < sizeof(line); i++) {
    n += sniprintf(line + n, sizeof(line) - n, "%02x ", data[i]);
  }
  line[n] = '\0';

  /* An HCI Command Complete is 04 0E len num_pkts opcode_lo opcode_hi status. */
  if (len >= 7 && data[0] == H4_TYPE_EVT && data[1] == 0x0E) {
    PBL_LOG_INFO("HCI evt: opcode 0x%04x status 0x%02x",
                 (unsigned)(data[4] | (data[5] << 8)), data[6]);
  }
  PBL_LOG_INFO("HCI rx: %s", line);

  s_evt_seen = true;
  return 0;
}

static const vhci_host_callback_t s_vhci_callbacks = {
    .notify_host_send_available = prv_notify_host_send_available,
    .notify_host_recv = prv_notify_host_recv,
};

static bool prv_send_hci_cmd(uint16_t opcode, const uint8_t *params, uint8_t plen) {
  uint8_t buf[4 + 32];

  if (plen > sizeof(buf) - 4) {
    return false;
  }

  buf[0] = H4_TYPE_CMD;
  buf[1] = (uint8_t)(opcode & 0xFF);
  buf[2] = (uint8_t)(opcode >> 8);
  buf[3] = plen;
  if (plen > 0) {
    memcpy(&buf[4], params, plen);
  }

  for (int i = 0; i < 1000 && !API_vhci_host_check_send_available(); i++) {
    pbl_sleep_ms(1);
  }
  if (!API_vhci_host_check_send_available()) {
    PBL_LOG_ERR("VHCI not accepting packets");
    return false;
  }

  s_evt_seen = false;
  API_vhci_host_send_packet(buf, plen + 4);

  /* The controller answers from its own task, so give it a moment. */
  for (int i = 0; i < 200 && !s_evt_seen; i++) {
    pbl_sleep_ms(5);
  }
  return s_evt_seen;
}

static bool prv_bring_up(void) {
  if (esp32c3_bt_controller_init() != 0 || esp32c3_bt_controller_enable() != 0) {
    return false;
  }
  API_vhci_host_register_callback(&s_vhci_callbacks);
  return prv_send_hci_cmd(HCI_OP_RESET, NULL, 0);
}

void command_bt_esp_init(void) {
  if (esp32c3_bt_controller_init() != 0) {
    prompt_send_response("controller init FAILED");
    return;
  }
  if (esp32c3_bt_controller_enable() != 0) {
    prompt_send_response("controller enable FAILED");
    return;
  }

  API_vhci_host_register_callback(&s_vhci_callbacks);

  prompt_send_response("controller up; sending HCI Reset");
  prompt_send_response(prv_send_hci_cmd(HCI_OP_RESET, NULL, 0) ? "HCI Reset: got event"
                                                               : "HCI Reset: NO RESPONSE");
}

static bool prv_start_advertising(void) {
  /* 100 ms interval, connectable undirected, all channels. */
  static const uint8_t adv_params[] = {
      0xA0, 0x00,       /* min interval, 0.625 ms units */
      0xA0, 0x00,       /* max interval */
      0x00,             /* ADV_IND, connectable undirected */
      0x00,             /* own address type: public */
      0x00,             /* peer address type */
      0, 0, 0, 0, 0, 0, /* peer address */
      0x07,             /* all three advertising channels */
      0x00,             /* no filtering */
  };
  if (!prv_send_hci_cmd(HCI_OP_LE_SET_ADV_PARAMS, adv_params, sizeof(adv_params))) {
    return false;
  }

  /* Flags (LE General Discoverable, BR/EDR not supported) + complete name.
   * The command always carries the full 31-byte field. */
  static const char name[] = "PebbleC3";
  uint8_t adv_data[32] = {0};
  uint8_t *p = &adv_data[1];
  *p++ = 2;
  *p++ = 0x01;
  *p++ = 0x06;
  *p++ = (uint8_t)(1 + strlen(name));
  *p++ = 0x09;
  memcpy(p, name, strlen(name));
  adv_data[0] = (uint8_t)(p - &adv_data[1] + strlen(name));

  if (!prv_send_hci_cmd(HCI_OP_LE_SET_ADV_DATA, adv_data, 32)) {
    return false;
  }

  uint8_t on = 1;
  return prv_send_hci_cmd(HCI_OP_LE_SET_ADV_ENABLE, &on, 1);
}

void command_bt_esp_adv(char *arg) {
  if (!esp32c3_bt_controller_is_enabled()) {
    prompt_send_response("controller not enabled; run 'bt esp init' first");
    return;
  }

  if (arg != NULL && arg[0] == '0') {
    uint8_t off = 0;
    prv_send_hci_cmd(HCI_OP_LE_SET_ADV_ENABLE, &off, 1);
    prompt_send_response("advertising off");
    return;
  }

  prompt_send_response(prv_start_advertising() ? "advertising as PebbleC3"
                                               : "advertising FAILED");
}

/* Boot path: same sequence as the console commands, but logging rather than
 * prompt_send_response(), which asserts when there is no prompt attached. */
void esp32c3_bt_autostart(void) {
  PBL_LOG_INFO("BLE autostart: bringing radio up");
  if (!prv_bring_up()) {
    PBL_LOG_ERR("BLE autostart: controller did not come up");
    return;
  }
  PBL_LOG_INFO("BLE autostart: HCI Reset acknowledged");
  if (prv_start_advertising()) {
    PBL_LOG_INFO("BLE autostart: advertising as PebbleC3");
    {
      /* The link layer only raises RWBLE_IRQ once it is actually keying the
       * radio, so the interrupt count is the cheapest proof that advertising
       * reached the air rather than just being accepted over HCI. */
      extern volatile uint32_t g_intr_dispatches;
      uint32_t before = g_intr_dispatches;
      pbl_sleep_ms(2000);
      PBL_LOG_INFO("BLE: link-layer ISRs in 2s: %u",
                   (unsigned)(g_intr_dispatches - before));
    }
  } else {
    PBL_LOG_ERR("BLE autostart: advertising FAILED");
  }
}
