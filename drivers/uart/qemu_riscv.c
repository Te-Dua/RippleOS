/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/* RISC-V QEMU virt machine UART driver (16550 compatible) */

#include <pbl/drivers/uart.h>
#include <pbl/drivers/uart/qemu.h>

#include <stddef.h>

/* 16550 UART registers */
#define UART_THR  0x00  /* TX holding register */
#define UART_LSR  0x05  /* Line status register */
#define LSR_THRE  0x20  /* TX holding register empty */

#define REG8(addr)  (*(volatile uint8_t *)(addr))

void uart_init(UARTDevice *dev) { (void)dev; }
void uart_init_open_drain(UARTDevice *dev) { (void)dev; }
void uart_init_tx_only(UARTDevice *dev) { (void)dev; }
void uart_init_rx_only(UARTDevice *dev) { (void)dev; }
void uart_deinit(UARTDevice *dev) { (void)dev; }
void uart_set_baud_rate(UARTDevice *dev, uint32_t baud_rate) { (void)dev; (void)baud_rate; }

void uart_write_byte(UARTDevice *dev, uint8_t data) {
  while (!(REG8(dev->base_addr + UART_LSR) & LSR_THRE)) {}
  REG8(dev->base_addr + UART_THR) = data;
}

uint8_t uart_read_byte(UARTDevice *dev) {
  return REG8(dev->base_addr);
}

bool uart_is_rx_ready(UARTDevice *dev) {
  return (REG8(dev->base_addr + UART_LSR) & 0x01) != 0;
}

bool uart_has_rx_overrun(UARTDevice *dev) { (void)dev; return false; }
bool uart_has_rx_framing_error(UARTDevice *dev) { (void)dev; return false; }
bool uart_is_tx_ready(UARTDevice *dev) {
  return (REG8(dev->base_addr + UART_LSR) & LSR_THRE) != 0;
}
bool uart_is_tx_complete(UARTDevice *dev) { return uart_is_tx_ready(dev); }
void uart_wait_for_tx_complete(UARTDevice *dev) { while (!uart_is_tx_complete(dev)) {} }
UARTRXErrorFlags uart_has_errored_out(UARTDevice *dev) { (void)dev; return (UARTRXErrorFlags){}; }
void uart_set_rx_interrupt_handler(UARTDevice *dev, UARTRXInterruptHandler h) { if(dev->state) dev->state->rx_irq_handler = h; }
void uart_set_tx_interrupt_handler(UARTDevice *dev, UARTTXInterruptHandler h) { if(dev->state) dev->state->tx_irq_handler = h; }
void uart_set_rx_interrupt_enabled(UARTDevice *dev, bool e) { (void)dev; (void)e; }
void uart_set_tx_interrupt_enabled(UARTDevice *dev, bool e) { (void)dev; (void)e; }
void uart_clear_all_interrupt_flags(UARTDevice *dev) { (void)dev; }
void uart_start_rx_dma(UARTDevice *dev, void *buf, uint32_t len) { (void)dev; (void)buf; (void)len; }
void uart_stop_rx_dma(UARTDevice *dev) { (void)dev; }
void uart_clear_rx_dma_buffer(UARTDevice *dev) { (void)dev; }
void uart_irq_handler(UARTDevice *dev) { (void)dev; }
