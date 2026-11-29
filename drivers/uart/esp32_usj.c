/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Console over the ESP32-C3 and ESP32-C6 USB Serial/JTAG controller.
 *
 * The peripheral looks nothing like a UART, but it is the only console
 * reachable over the boards' USB connectors (UART0 goes to the GPIO20/21
 * header), so it is their serial port. The ROM enumerates and clocks it; there
 * is no line setting to apply. Both chips have the same block, at different
 * addresses.
 */

#include <errno.h>
#include <stdint.h>

#include <pbl/drivers/uart.h>
#include <pbl/drivers/uart/esp32_usj.h>
#include <pbl/util/misc.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))

#define USJ_EP1(base)      REG32((base) + 0x0000) /* RDWR_BYTE */
#define USJ_EP1_CONF(base) REG32((base) + 0x0004)
#define USJ_INT_RAW(base)  REG32((base) + 0x0008)
#define USJ_INT_ENA(base)  REG32((base) + 0x0010)
#define USJ_INT_CLR(base)  REG32((base) + 0x0014)

#define USJ_WR_DONE           (1 << 0)
#define USJ_IN_EP_DATA_FREE   (1 << 1)
#define USJ_OUT_EP_DATA_AVAIL (1 << 2)

/* Bit 0 is JTAG_IN_FLUSH and bit 1 SOF. */
#define USJ_SERIAL_OUT_RECV_PKT_INT (1 << 2)

/* Bounded spin so an absent/idle USB host never wedges the firmware. */
#define USJ_SPIN_LIMIT 50000

/* Set once the spin has expired, cleared as soon as the endpoint drains
 * again. Without it, an unplugged board pays the full spin on every single
 * byte: the 64-byte IN FIFO fills, no host ever empties it, and DATA_FREE
 * never returns. That is milliseconds per character, which stalls whatever
 * task is logging -- enough to freeze a display update midway and trip the
 * task watchdog. Runtime logging is per byte, so this path is hot. */
static bool s_host_absent;

/* The IN endpoint FIFO, and how much is sitting in it uncommitted. */
#define USJ_FIFO_SIZE 64
static uint8_t s_pending;

static uintptr_t prv_base(const struct pbl_uart *uart) {
  return PBL_CONTAINER_OF(uart, const struct pbl_uart_esp32_usj, uart)->base;
}

static bool prv_wait_writable(uintptr_t base) {
  if (USJ_EP1_CONF(base) & USJ_IN_EP_DATA_FREE) {
    s_host_absent = false;
    return true;
  }

  if (s_host_absent) {
    return false;
  }

  for (int i = 0; i < USJ_SPIN_LIMIT; i++) {
    if (USJ_EP1_CONF(base) & USJ_IN_EP_DATA_FREE) {
      return true;
    }
  }

  s_host_absent = true;
  return false;
}

static int prv_early_init(const struct pbl_uart *uart) {
  const uintptr_t base = prv_base(uart);

  USJ_INT_ENA(base) = 0;
  USJ_INT_CLR(base) = 0xFFFFFFFF;

  return 0;
}

static int prv_init(const struct pbl_uart *uart) {
  /* The board routes the interrupt to pbl_uart_esp32_usj_irq_handler(), if it takes input. */
  return 0;
}

static int prv_configure(const struct pbl_uart *uart, const struct pbl_uart_config *cfg) {
  /* USB CDC: the baud rate is meaningless. */
  if (cfg->parity != PBL_UART_PARITY_NONE || cfg->flow_ctrl != PBL_UART_FLOW_CTRL_NONE) {
    return -ENOTSUP;
  }

  return 0;
}

static void prv_poll_out(const struct pbl_uart *uart, uint8_t c) {
  const uintptr_t base = prv_base(uart);

  if (!prv_wait_writable(base)) {
    return;
  }
  USJ_EP1(base) = c;

  /*
   * Bytes written to EP1 sit in the 64-byte IN FIFO until WR_DONE commits them
   * as a USB packet. Commit on a newline so a log line appears as soon as it is
   * finished, and before the FIFO can fill so nothing is ever thrown away.
   */
  if (++s_pending >= USJ_FIFO_SIZE - 1 || c == '\n') {
    USJ_EP1_CONF(base) = USJ_WR_DONE;
    s_pending = 0;
  }
}

static void prv_flush(const struct pbl_uart *uart) {
  const uintptr_t base = prv_base(uart);

  /* Push whatever is buffered out as a USB packet. */
  USJ_EP1_CONF(base) = USJ_WR_DONE;
  s_pending = 0;
  (void)prv_wait_writable(base);
}

static int prv_rx_enable(const struct pbl_uart *uart) {
  USJ_INT_ENA(prv_base(uart)) |= USJ_SERIAL_OUT_RECV_PKT_INT;

  return 0;
}

static void prv_rx_disable(const struct pbl_uart *uart) {
  USJ_INT_ENA(prv_base(uart)) &= ~USJ_SERIAL_OUT_RECV_PKT_INT;
}

void pbl_uart_esp32_usj_irq_handler(const struct pbl_uart_esp32_usj *usj) {
  const uintptr_t base = usj->base;
  const uint32_t status = USJ_INT_RAW(base);

  if ((status & USJ_SERIAL_OUT_RECV_PKT_INT) != 0U) {
    // Bytes left once reception is disabled stay in the endpoint for the next interrupt
    while (usj->uart.state->rx_enabled && (USJ_EP1_CONF(base) & USJ_OUT_EP_DATA_AVAIL) != 0U) {
      (void)pbl_uart_receive(&usj->uart, (uint8_t)(USJ_EP1(base) & 0xFF));
    }
  }

  USJ_INT_CLR(base) = status;
}

const struct pbl_uart_ops pbl_uart_esp32_usj_ops = {
  .init = prv_init,
  .early_init = prv_early_init,
  .configure = prv_configure,
  .poll_out = prv_poll_out,
  .flush = prv_flush,
  .rx_enable = prv_rx_enable,
  .rx_disable = prv_rx_disable,
};
