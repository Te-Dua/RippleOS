/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C6 UART driver for PebbleOS
 *
 * UART0 at 0x60000000 is used for debug serial (GPIO20 RX, GPIO21 TX).
 * The ROM bootloader leaves UART0 configured at 115200 baud, so for
 * initial boot we rely on that default configuration.
 */

#include <pbl/drivers/uart.h>
#include <pbl/drivers/uart/qemu.h>

#include <stddef.h>

/* ── ESP32-C6 UART registers (relative to base_addr) ─────────────── */

#define UART_FIFO_REG          0x0000  /* R/W FIFO data */
#define UART_INT_RAW_REG       0x0004
#define UART_INT_ST_REG        0x0008
#define UART_INT_ENA_REG       0x000C
#define UART_INT_CLR_REG       0x0010
#define UART_CLKDIV_REG        0x0014
#define UART_STATUS_REG        0x001C
#define UART_CONF0_REG         0x0020
#define UART_CONF1_REG         0x0024

/* UART_STATUS_REG bits */
#define UART_RXFIFO_CNT_MASK   0x3FF        /* bits [9:0] */
#define UART_TXFIFO_CNT_MASK   (0x3FF << 16) /* bits [25:16] */
#define UART_TXFIFO_CNT_SHIFT  16
#define UART_ST_UTX_OUT_IDLE   (1 << 29)    /* TX FSM idle */

/* UART_INT bits */
#define UART_RXFIFO_FULL_INT   (1 << 0)
#define UART_TXFIFO_EMPTY_INT  (1 << 1)
#define UART_RXFIFO_OVF_INT    (1 << 4)
#define UART_FRM_ERR_INT       (1 << 3)

/* TX FIFO depth */
#define UART_TX_FIFO_SIZE      128

#define REG32(addr)  (*(volatile uint32_t *)(addr))

/* ── USB Serial/JTAG controller ──────────────────────────────────── */

/*
 * The USB Serial/JTAG peripheral looks nothing like a UART, but it is the
 * only console reachable over the board's USB connector (UART0 goes to the
 * GPIO20/21 header). Devices with USJ_BASE as their base address are routed
 * here so dbgserial output shows up on the USB CDC port.
 */

/* 0x6000f000 here, not the C3's 0x60043000. */
#define USJ_BASE               0x6000F000
#define USJ_EP1                REG32(USJ_BASE + 0x0000)  /* RDWR_BYTE */
#define USJ_EP1_CONF           REG32(USJ_BASE + 0x0004)
#define USJ_INT_RAW            REG32(USJ_BASE + 0x0008)
#define USJ_INT_ENA            REG32(USJ_BASE + 0x0010)
#define USJ_INT_CLR            REG32(USJ_BASE + 0x0014)

#define USJ_WR_DONE            (1 << 0)
#define USJ_IN_EP_DATA_FREE    (1 << 1)
#define USJ_OUT_EP_DATA_AVAIL  (1 << 2)

#define USJ_SERIAL_OUT_RECV_PKT_INT (1 << 2)
#define USJ_SERIAL_IN_EMPTY_INT     (1 << 3)

/* Bounded spin so an absent/idle USB host never wedges the firmware. */
#define USJ_SPIN_LIMIT         50000

#define IS_USJ(dev)            ((dev)->base_addr == USJ_BASE)

/* Set once the spin has expired, cleared as soon as the endpoint drains
 * again. Without it, an unplugged board pays the full spin on every single
 * byte: the 64-byte IN FIFO fills, no host ever empties it, and DATA_FREE
 * never returns. That is milliseconds per character, which stalls whatever
 * task is logging -- enough to freeze a display update midway and trip the
 * task watchdog. Runtime logging is per byte, so this path is hot. */
static bool s_usj_host_absent;

/* The IN endpoint FIFO, and how much is sitting in it uncommitted. */
#define USJ_FIFO_SIZE 64
static uint8_t s_usj_pending;

static bool prv_usj_wait_writable(void) {
  if (USJ_EP1_CONF & USJ_IN_EP_DATA_FREE) {
    s_usj_host_absent = false;
    return true;
  }

  if (s_usj_host_absent) {
    return false;
  }

  for (int i = 0; i < USJ_SPIN_LIMIT; i++) {
    if (USJ_EP1_CONF & USJ_IN_EP_DATA_FREE) {
      return true;
    }
  }

  s_usj_host_absent = true;
  return false;
}

/* ── GPIO matrix for UART pin routing ────────────────────────────── */

#define GPIO_BASE              0x60091000
#define GPIO_FUNC_OUT_SEL(n)   REG32(GPIO_BASE + 0x0554 + (n) * 4)

#define IO_MUX_BASE            0x60090000
#define IO_MUX_GPIO(n)         REG32(IO_MUX_BASE + 0x0004 + (n) * 4)

/* GPIO matrix output signal indices */
/* U0TXD and U0RXD are both matrix signal 6 on this part (esp-hal's
 * esp-metadata/devices/esp32c6/gpio.toml); the out- and in-select arrays are
 * separate, so one index serves both directions. */
#define GPIO_FUNC_UART0_TXD    6

/* GPIO matrix input signal configuration */
#define GPIO_FUNC_IN_SEL_BASE  (GPIO_BASE + 0x0154)
#define GPIO_FUNC_IN_SEL(sig)  REG32(GPIO_FUNC_IN_SEL_BASE + (sig) * 4)
#define GPIO_SIG_UART0_RXD     6

/* Bit 7, not the C3's bit 6: in_sel is six bits wide on this part, so
 * in_inv_sel and sig_in_sel both sit one bit higher. The C3 value selected an
 * inverted input off the pad instead of the matrix. */
#define GPIO_SIG_IN_SEL        (1u << 7)

static void prv_configure_pins(void) {
  /* Configure GPIO21 as UART0 TX via GPIO matrix */
  /* IO_MUX: function 1 (GPIO), enable output */
  IO_MUX_GPIO(21) = (1 << 12);  /* MCU_SEL=1 (GPIO function), default drive */
  /* Route UART0 TXD signal to GPIO21 */
  GPIO_FUNC_OUT_SEL(21) = GPIO_FUNC_UART0_TXD;

  /* Configure GPIO20 as UART0 RX via GPIO matrix */
  IO_MUX_GPIO(20) = (1 << 12) | (1 << 9);  /* MCU_SEL=1, FUN_IE=1 (input enable) */
  /* Route GPIO20 to UART0 RXD input signal */
  GPIO_FUNC_IN_SEL(GPIO_SIG_UART0_RXD) = (20 & 0x3F) | GPIO_SIG_IN_SEL;
}

static void prv_configure_baud(uint32_t base_addr, uint32_t baud) {
  /*
   * ESP32-C6 UART baud rate = APB_CLK / divisor.
   * After ROM boot the APB clock is at 40MHz (XTAL). Once we switch to
   * PLL the APB clock becomes 80MHz, but we start with 40MHz.
   * divisor = (integral << 4) | frac   — stored in UART_CLKDIV_REG
   *
   * For 115200 @ 40MHz: 40000000 / 115200 = 347.222...
   *   integral = 347, frac = round(0.222 * 16) = 4
   */
  uint32_t apb_clk = 40000000;
  uint32_t div_int = apb_clk / baud;
  uint32_t div_frac = ((apb_clk % baud) * 16 + baud / 2) / baud;
  REG32(base_addr + UART_CLKDIV_REG) = (div_int & 0xFFFFF) | ((div_frac & 0xF) << 20);
}

/* ── UART interface implementation ────────────────────────────────── */

void uart_init(UARTDevice *dev) {
  if (IS_USJ(dev)) {
    /* Enumerated and clocked by the ROM; only interrupts need clearing. */
    USJ_INT_ENA = 0;
    USJ_INT_CLR = 0xFFFFFFFF;
    return;
  }

  prv_configure_pins();
  prv_configure_baud(dev->base_addr, 115200);

  /* Reset and configure: 8N1, no flow control */
  REG32(dev->base_addr + UART_CONF0_REG) =
      (3 << 0)   /* BIT_NUM = 3 → 8 data bits */
    | (0 << 2)   /* STOP_BIT_NUM = 0 → 1 stop bit */
    | (0 << 4)   /* PARITY_EN = 0 */
    | (1 << 26)  /* TXFIFO_RST */
    | (1 << 25); /* RXFIFO_RST */

  /* Clear FIFO reset bits */
  REG32(dev->base_addr + UART_CONF0_REG) &= ~((1 << 26) | (1 << 25));

  /* Set RX FIFO full threshold to 1 byte for immediate interrupt */
  REG32(dev->base_addr + UART_CONF1_REG) =
      (1 << 0);   /* RXFIFO_FULL_THRHD = 1 */

  /* Clear any pending interrupts */
  REG32(dev->base_addr + UART_INT_CLR_REG) = 0xFFFFFFFF;
  /* Disable all interrupts initially */
  REG32(dev->base_addr + UART_INT_ENA_REG) = 0;
}

void uart_init_open_drain(UARTDevice *dev) { uart_init(dev); }
void uart_init_tx_only(UARTDevice *dev) { uart_init(dev); }
void uart_init_rx_only(UARTDevice *dev) { uart_init(dev); }
void uart_deinit(UARTDevice *dev) { (void)dev; }

void uart_set_baud_rate(UARTDevice *dev, uint32_t baud_rate) {
  if (IS_USJ(dev)) {
    return;  /* USB CDC — baud rate is meaningless */
  }
  prv_configure_baud(dev->base_addr, baud_rate);
}

void uart_write_byte(UARTDevice *dev, uint8_t data) {
  if (IS_USJ(dev)) {
    if (!prv_usj_wait_writable()) {
      return;
    }
    USJ_EP1 = data;

    /*
     * Bytes written to EP1 sit in the 64-byte IN FIFO until WR_DONE commits
     * them as a USB packet. Nothing here used to do that -- only
     * uart_wait_for_tx_complete() did, which the board drives from a
     * once-a-second timer. So the FIFO filled, IN_EP_DATA_FREE went false,
     * the bounded spin latched s_usj_host_absent, and from then on every byte
     * was dropped. The console emitted a single character and went quiet.
     *
     * Commit on a newline so a log line appears as soon as it is finished,
     * and before the FIFO can fill so nothing is ever thrown away. The
     * one-second flush stays useful for a partial line sitting in the FIFO.
     */
    if (++s_usj_pending >= USJ_FIFO_SIZE - 1 || data == '\n') {
      USJ_EP1_CONF = USJ_WR_DONE;
      s_usj_pending = 0;
    }
    return;
  }

  /* Wait until TX FIFO has space */
  while (((REG32(dev->base_addr + UART_STATUS_REG) & UART_TXFIFO_CNT_MASK)
          >> UART_TXFIFO_CNT_SHIFT) >= UART_TX_FIFO_SIZE) {}
  REG32(dev->base_addr + UART_FIFO_REG) = data;
}

uint8_t uart_read_byte(UARTDevice *dev) {
  if (IS_USJ(dev)) {
    return (uint8_t)(USJ_EP1 & 0xFF);
  }
  return (uint8_t)(REG32(dev->base_addr + UART_FIFO_REG) & 0xFF);
}

bool uart_is_rx_ready(UARTDevice *dev) {
  if (IS_USJ(dev)) {
    return (USJ_EP1_CONF & USJ_OUT_EP_DATA_AVAIL) != 0;
  }
  return (REG32(dev->base_addr + UART_STATUS_REG) & UART_RXFIFO_CNT_MASK) > 0;
}

bool uart_has_rx_overrun(UARTDevice *dev) {
  if (IS_USJ(dev)) {
    return false;
  }
  return (REG32(dev->base_addr + UART_INT_RAW_REG) & UART_RXFIFO_OVF_INT) != 0;
}

bool uart_has_rx_framing_error(UARTDevice *dev) {
  if (IS_USJ(dev)) {
    return false;
  }
  return (REG32(dev->base_addr + UART_INT_RAW_REG) & UART_FRM_ERR_INT) != 0;
}

bool uart_is_tx_ready(UARTDevice *dev) {
  if (IS_USJ(dev)) {
    return (USJ_EP1_CONF & USJ_IN_EP_DATA_FREE) != 0;
  }
  return ((REG32(dev->base_addr + UART_STATUS_REG) & UART_TXFIFO_CNT_MASK)
          >> UART_TXFIFO_CNT_SHIFT) < UART_TX_FIFO_SIZE;
}

bool uart_is_tx_complete(UARTDevice *dev) {
  if (IS_USJ(dev)) {
    return (USJ_EP1_CONF & USJ_IN_EP_DATA_FREE) != 0;
  }
  uint32_t status = REG32(dev->base_addr + UART_STATUS_REG);
  uint32_t tx_cnt = (status & UART_TXFIFO_CNT_MASK) >> UART_TXFIFO_CNT_SHIFT;
  return (tx_cnt == 0) && (status & UART_ST_UTX_OUT_IDLE);
}

void uart_wait_for_tx_complete(UARTDevice *dev) {
  if (IS_USJ(dev)) {
    /* Push whatever is buffered out as a USB packet. */
    USJ_EP1_CONF = USJ_WR_DONE;
    s_usj_pending = 0;
    prv_usj_wait_writable();
    return;
  }
  while (!uart_is_tx_complete(dev)) {}
}

UARTRXErrorFlags uart_has_errored_out(UARTDevice *dev) {
  (void)dev;
  return (UARTRXErrorFlags){};
}

void uart_set_rx_interrupt_handler(UARTDevice *dev, UARTRXInterruptHandler h) {
  if (dev->state) dev->state->rx_irq_handler = h;
}

void uart_set_tx_interrupt_handler(UARTDevice *dev, UARTTXInterruptHandler h) {
  if (dev->state) dev->state->tx_irq_handler = h;
}

void uart_set_rx_interrupt_enabled(UARTDevice *dev, bool enabled) {
  if (dev->state) dev->state->rx_int_enabled = enabled;
  if (IS_USJ(dev)) {
    if (enabled) {
      USJ_INT_ENA |= USJ_SERIAL_OUT_RECV_PKT_INT;
    } else {
      USJ_INT_ENA &= ~USJ_SERIAL_OUT_RECV_PKT_INT;
    }
    return;
  }
  uint32_t ena = REG32(dev->base_addr + UART_INT_ENA_REG);
  if (enabled) {
    ena |= UART_RXFIFO_FULL_INT;
  } else {
    ena &= ~UART_RXFIFO_FULL_INT;
  }
  REG32(dev->base_addr + UART_INT_ENA_REG) = ena;
}

void uart_set_tx_interrupt_enabled(UARTDevice *dev, bool enabled) {
  if (dev->state) dev->state->tx_int_enabled = enabled;
  if (IS_USJ(dev)) {
    if (enabled) {
      USJ_INT_ENA |= USJ_SERIAL_IN_EMPTY_INT;
    } else {
      USJ_INT_ENA &= ~USJ_SERIAL_IN_EMPTY_INT;
    }
    return;
  }
  uint32_t ena = REG32(dev->base_addr + UART_INT_ENA_REG);
  if (enabled) {
    ena |= UART_TXFIFO_EMPTY_INT;
  } else {
    ena &= ~UART_TXFIFO_EMPTY_INT;
  }
  REG32(dev->base_addr + UART_INT_ENA_REG) = ena;
}

void uart_clear_all_interrupt_flags(UARTDevice *dev) {
  if (IS_USJ(dev)) {
    USJ_INT_CLR = 0xFFFFFFFF;
    return;
  }
  REG32(dev->base_addr + UART_INT_CLR_REG) = 0xFFFFFFFF;
}

void uart_start_rx_dma(UARTDevice *dev, void *buf, uint32_t len) {
  (void)dev; (void)buf; (void)len;
}

void uart_stop_rx_dma(UARTDevice *dev) { (void)dev; }
void uart_clear_rx_dma_buffer(UARTDevice *dev) { (void)dev; }

void uart_irq_handler(UARTDevice *dev) {
  if (IS_USJ(dev)) {
    uint32_t status = USJ_INT_RAW;
    if ((status & USJ_SERIAL_OUT_RECV_PKT_INT) && dev->state && dev->state->rx_irq_handler) {
      while (uart_is_rx_ready(dev)) {
        uint8_t byte = uart_read_byte(dev);
        UARTRXErrorFlags err = {};
        dev->state->rx_irq_handler(dev, byte, &err);
      }
    }
    if ((status & USJ_SERIAL_IN_EMPTY_INT) && dev->state && dev->state->tx_irq_handler) {
      dev->state->tx_irq_handler(dev);
    }
    USJ_INT_CLR = status;
    return;
  }

  uint32_t status = REG32(dev->base_addr + UART_INT_ST_REG);

  if ((status & UART_RXFIFO_FULL_INT) && dev->state && dev->state->rx_irq_handler) {
    while (uart_is_rx_ready(dev)) {
      uint8_t byte = uart_read_byte(dev);
      UARTRXErrorFlags err = {};
      dev->state->rx_irq_handler(dev, byte, &err);
    }
  }

  if ((status & UART_TXFIFO_EMPTY_INT) && dev->state && dev->state->tx_irq_handler) {
    dev->state->tx_irq_handler(dev);
  }

  /* Clear handled interrupts */
  REG32(dev->base_addr + UART_INT_CLR_REG) = status;
}
