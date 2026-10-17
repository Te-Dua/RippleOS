/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! Raw early-boot console over the USB Serial/JTAG endpoint, used before
//! dbgserial and the UART driver are up. Lived in fw/main.c, where 46 lines
//! of ESP32-C3 register access sat behind #if defined(CONFIG_SOC_ESP32C3).

#include <stdbool.h>
#include <stdint.h>

/* USB Serial/JTAG controller for debug output over USB */
#define USB_SERIAL_JTAG_EP1       (*(volatile uint32_t *)0x60043000)
#define USB_SERIAL_JTAG_EP1_CONF  (*(volatile uint32_t *)0x60043004)
/* Set once the spin has expired, cleared as soon as the endpoint drains again.
 * Without it an unplugged board pays the full spin for every chunk: the 64-byte
 * IN FIFO fills, no host ever empties it, and IN_EP_DATA_FREE never comes back.
 * That stalls whichever task is printing -- and this is called from the touch
 * ISR, so it stalls everything. uart_write_byte() carries the same guard for
 * the same reason; see the commit that added it. */
static bool s_rv_puts_host_absent;

static bool prv_rv_puts_writable(void) {
  if (USB_SERIAL_JTAG_EP1_CONF & (1 << 1)) {
    s_rv_puts_host_absent = false;
    return true;
  }

  if (s_rv_puts_host_absent) {
    return false;
  }

  for (int i = 0; i < 50000; i++) {
    if (USB_SERIAL_JTAG_EP1_CONF & (1 << 1)) {
      return true;
    }
  }

  s_rv_puts_host_absent = true;
  return false;
}

void rv_puts(const char *s) {
  while (*s) {
    if (!prv_rv_puts_writable()) {
      return;
    }
    int n = 0;
    while (*s && n < 64) {
      USB_SERIAL_JTAG_EP1 = *s++;
      n++;
    }
    USB_SERIAL_JTAG_EP1_CONF |= (1 << 0); /* WR_DONE */
  }
}

