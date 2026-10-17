/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C6 peripheral base addresses.
 *
 * The C3 port hardcodes addresses at each use site (drivers/gpio/esp32c3.c,
 * soc/esp32c3/intr.c). That makes every fork a scavenger hunt, so this chip
 * collects them in one header instead.
 *
 * Every base below was taken from the esp32c6 PAC's SVD-derived peripheral
 * table (esp-pacs, Periph<..., BASE>), not from the C3 by analogy. Two that
 * looked like they should carry over do not: SYSTIMER is at 0x6000_a000 here
 * (0x6008_8000 is AES on this part), and the USB Serial/JTAG block that
 * console.c writes moves from 0x6004_3000 to 0x6000_f000.
 */

#pragma once

#include <stdint.h>

#define ESP32C6_UART0_BASE     0x60000000
#define ESP32C6_UART1_BASE     0x60001000
#define ESP32C6_SPI0_BASE      0x60002000
#define ESP32C6_SPI1_BASE      0x60003000
#define ESP32C6_I2C0_BASE      0x60004000
#define ESP32C6_APB_SARADC_BASE 0x6000E000
#define ESP32C6_USB_DEVICE_BASE 0x6000F000
#define ESP32C6_LEDC_BASE      0x60007000
#define ESP32C6_TIMG0_BASE     0x60008000
#define ESP32C6_TIMG1_BASE     0x60009000
#define ESP32C6_GDMA_BASE      0x60080000
#define ESP32C6_SPI2_BASE      0x60081000
#define ESP32C6_SYSTIMER_BASE  0x6000A000
#define ESP32C6_IO_MUX_BASE    0x60090000
#define ESP32C6_GPIO_BASE      0x60091000
#define ESP32C6_PCR_BASE       0x60096000
#define ESP32C6_INTMTX_BASE    0x60010000 /* PAC: INTERRUPT_CORE0 */
#define ESP32C6_INTPRI_BASE    0x600C5000
#define ESP32C6_PLIC_MX_BASE   0x20001000
#define ESP32C6_CLINT_BASE     0x20000000
#define ESP32C6_PMU_BASE       0x600B0000
#define ESP32C6_LP_CLKRST_BASE 0x600B0400
#define ESP32C6_EFUSE_BASE     0x600B0800
#define ESP32C6_EXTMEM_BASE    0x600C8000
#define ESP32C6_LP_WDT_BASE    0x600B1C00

#define ESP32C6_REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))

/*
 * Unlike the C3, the C6's SRAM is a single unified window: a physical byte has
 * one address on both the instruction and data buses. The C3's 0x700000
 * instruction/data skew (soc/esp32c3/linker-rom-start.ld) does not exist here,
 * so __iram_data_start == __iram_start.
 */
#define ESP32C6_SRAM_BASE      0x40800000
#define ESP32C6_SRAM_SIZE      0x80000 /* 512K HP SRAM */
#define ESP32C6_FLASH_XIP_BASE 0x42000000
