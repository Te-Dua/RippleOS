/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C3 I2C HAL for PebbleOS
 *
 * Uses the ESP32-C3 hardware I2C controller (I2C_EXT0) in master mode
 * with FIFO data access and interrupt-driven completion.
 *
 * I2C0 base address: 0x60013000
 * GPIO matrix signals: SCL=53, SDA=54
 * Peripheral interrupt source: 29 (I2C_EXT0_INTR)
 * Clock: SYSTEM_PERIP_CLK_EN0 bit 7
 */

#include <pbl/drivers/i2c/esp32c3.h>
#include <pbl/util/misc.h>

#include "system/passert.h"
#include <pbl/logging/logging.h>


/* ── I2C0 register base ──────────────────────────────────────────── */

#define I2C0_BASE               0x60013000

#define I2C_REG(off)            (*(volatile uint32_t *)(I2C0_BASE + (off)))

/* Timing registers */
#define I2C_SCL_LOW_PERIOD      I2C_REG(0x0000)
#define I2C_SDA_HOLD            I2C_REG(0x0030)
#define I2C_SDA_SAMPLE          I2C_REG(0x0034)
#define I2C_SCL_HIGH_PERIOD     I2C_REG(0x0038)
#define I2C_SCL_START_HOLD      I2C_REG(0x0040)
#define I2C_SCL_RSTART_SETUP    I2C_REG(0x0044)
#define I2C_SCL_STOP_HOLD       I2C_REG(0x0048)
#define I2C_SCL_STOP_SETUP      I2C_REG(0x004C)
#define I2C_SCL_ST_TO           I2C_REG(0x0078)
#define I2C_SCL_MAIN_ST_TO      I2C_REG(0x007C)

/* Configuration registers */
#define I2C_CTR                 I2C_REG(0x0004)
#define I2C_SR                  I2C_REG(0x0008)
#define I2C_TO                  I2C_REG(0x000C)
#define I2C_FIFO_CONF           I2C_REG(0x0018)
#define I2C_DATA                I2C_REG(0x001C)
#define I2C_FILTER_CFG          I2C_REG(0x0050)
#define I2C_CLK_CONF            I2C_REG(0x0054)
#define I2C_SCL_SP_CONF         I2C_REG(0x0080)

/* Interrupt registers */
#define I2C_INT_RAW             I2C_REG(0x0020)
#define I2C_INT_CLR             I2C_REG(0x0024)
#define I2C_INT_ENA             I2C_REG(0x0028)
#define I2C_INT_STATUS          I2C_REG(0x002C)

/* Command registers (8 total, spaced 4 bytes apart) */
#define I2C_COMD(n)             I2C_REG(0x0058 + (n) * 4)

/* FIFO status */
#define I2C_FIFO_ST             I2C_REG(0x0014)

/* ── I2C_CTR bit positions ───────────────────────────────────────── */

#define CTR_SDA_FORCE_OUT       (1 << 0)
#define CTR_SCL_FORCE_OUT       (1 << 1)
#define CTR_SAMPLE_SCL_LEVEL    (1 << 2)
#define CTR_MS_MODE             (1 << 4)  /* 1 = master */
#define CTR_TRANS_START         (1 << 5)
#define CTR_CLK_EN              (1 << 8)
#define CTR_CONF_UPGATE         (1 << 11)
#define CTR_FSM_RST             (1 << 12)

/* ── Command opcodes (bits [13:11] of COMD register) ─────────────── */

#define CMD_RSTART              (6 << 11)
#define CMD_WRITE               (1 << 11)
#define CMD_READ                (3 << 11)
#define CMD_STOP                (2 << 11)
#define CMD_END                 (4 << 11)

/* ack_check_en = bit 8, ack_exp = bit 9, ack_value = bit 10 */
#define CMD_ACK_CHECK_EN        (1 << 8)
#define CMD_ACK_EXP_ACK        0           /* expect ACK (0) */
#define CMD_ACK_VALUE_ACK      0           /* send ACK (0) */
#define CMD_ACK_VALUE_NACK     (1 << 10)   /* send NACK (1) */

/* ── Interrupt bits (ESP32-C3 TRM §11.6, I2C_INT_STATUS_REG) ────── */

#define INT_END_DETECT         (1 << 3)
#define INT_ARB_LOST           (1 << 5)
#define INT_TRANS_COMPLETE     (1 << 7)
#define INT_TIME_OUT           (1 << 8)
#define INT_NACK               (1 << 10)
#define INT_ALL                0x7FFFF

/* ── GPIO matrix / peripheral clock ──────────────────────────────── */

#define GPIO_FUNC_IN_SEL_CFG(n)  (*(volatile uint32_t *)(0x60004154 + (n) * 4))
#define GPIO_FUNC_OUT_SEL_CFG(n) (*(volatile uint32_t *)(0x60004554 + (n) * 4))
#define GPIO_ENABLE_W1TS         (*(volatile uint32_t *)0x60004024)
#define IO_MUX_REG(n)            (*(volatile uint32_t *)(0x60009004 + (n) * 4))
#define GPIO_PIN_REG(n)          (*(volatile uint32_t *)(0x60004074 + (n) * 4))

#define I2C0_SCL_SIG            53
#define I2C0_SDA_SIG            54

/* System clock/reset control */
#define SYSTEM_BASE_ADDR        0x600C0000
#define SYSTEM_PERIP_CLK_EN0    (*(volatile uint32_t *)(SYSTEM_BASE_ADDR + 0x0010))
#define SYSTEM_PERIP_RST_EN0    (*(volatile uint32_t *)(SYSTEM_BASE_ADDR + 0x0018))
#define SYSTEM_I2C_EXT0_CLK_EN  (1 << 7)
#define SYSTEM_I2C_EXT0_RST     (1 << 7)

/* Interrupt matrix */
#define INTMTX_BASE             0x600C2000
/* I2C_EXT0 is peripheral source 29; register at base + 29*4 = base + 0x74 */
#define I2C_EXT0_INT_MAP_REG    (*(volatile uint32_t *)(INTMTX_BASE + 0x074))
#define CPU_INT_ENABLE_REG      (*(volatile uint32_t *)(INTMTX_BASE + 0x104))
#define CPU_INT_TYPE_REG        (*(volatile uint32_t *)(INTMTX_BASE + 0x108))
#define CPU_INT_CLEAR_REG       (*(volatile uint32_t *)(INTMTX_BASE + 0x10C))
#define CPU_INT_PRI_REG(n)      (*(volatile uint32_t *)(INTMTX_BASE + 0x114 + (n) * 4))

/* ── Timing parameters for 100kHz I2C at XTAL_CLK=40MHz ─────────── */

/* I2C_SCLK derived from XTAL_CLK (40MHz) via fractional divider.
 * Set divider to 8 → I2C_SCLK = 5MHz.
 * SCL period = (SCL_LOW_PERIOD + 1 + SCL_HIGH_PERIOD + 1 +
 *               SCL_WAIT_HIGH_PERIOD + 1) * T_I2C_SCLK
 * For ~100kHz: (24 + 1 + 12 + 1 + 12 + 1) * 200ns ≈ 10.2µs → ~98kHz */
#define TIMING_SCLK_DIV_NUM     7    /* divider = 7 + 1 = 8 → 5MHz */
#define TIMING_SCL_LOW          24
#define TIMING_SCL_HIGH         12
#define TIMING_SCL_WAIT_HIGH    12
#define TIMING_SDA_HOLD         10
#define TIMING_SDA_SAMPLE       10
#define TIMING_SCL_START_HOLD   12
#define TIMING_SCL_RSTART_SETUP 12
#define TIMING_SCL_STOP_HOLD    12
#define TIMING_SCL_STOP_SETUP   12
#define TIMING_SCL_FILTER       0    /* disabled — external pull-ups */
#define TIMING_SDA_FILTER       0

/* ── Pin configuration ───────────────────────────────────────────── */

static void prv_configure_gpio(uint8_t gpio, uint8_t signal, bool is_output) {
  /* Set IO_MUX MCU_SEL to 1 (GPIO function) for pins that default to SPI flash */
  if (gpio == 4 || gpio == 5 || gpio == 6 || gpio == 7 || gpio == 10) {
    IO_MUX_REG(gpio) = (IO_MUX_REG(gpio) & ~(7u << 12)) | (1u << 12);
  }

  /* Configure pad as open-drain with pull-up */
  GPIO_PIN_REG(gpio) |= (1 << 2);  /* pad_driver = open-drain */
  IO_MUX_REG(gpio) |= (1 << 8);    /* FUN_PU = pull-up enable */
  IO_MUX_REG(gpio) &= ~(1 << 7);   /* FUN_PD = pull-down disable */

  /* Route via GPIO matrix: output + input */
  GPIO_FUNC_OUT_SEL_CFG(gpio) = signal;
  GPIO_ENABLE_W1TS = (1u << gpio);

  /* Input: connect GPIO pin to peripheral signal */
  GPIO_FUNC_IN_SEL_CFG(signal) = (1 << 6) | gpio;  /* bit6=sig_in_sel, bits[4:0]=gpio */
}

/* ── Bus operations ──────────────────────────────────────────────── */

static const struct pbl_i2c_esp32c3 *prv_i2c(const struct pbl_i2c_bus *bus) {
  return container_of(bus, const struct pbl_i2c_esp32c3, bus);
}

static int prv_init(const struct pbl_i2c_bus *bus) {
  const struct pbl_i2c_esp32c3 *hal = prv_i2c(bus);

  /* Enable I2C peripheral clock */
  SYSTEM_PERIP_CLK_EN0 |= SYSTEM_I2C_EXT0_CLK_EN;
  SYSTEM_PERIP_RST_EN0 &= ~SYSTEM_I2C_EXT0_RST;

  /* Brief reset pulse */
  SYSTEM_PERIP_RST_EN0 |= SYSTEM_I2C_EXT0_RST;
  for (volatile int i = 0; i < 100; i++) {}
  SYSTEM_PERIP_RST_EN0 &= ~SYSTEM_I2C_EXT0_RST;

  /* Configure GPIO pins for I2C */
  prv_configure_gpio(hal->scl_gpio, I2C0_SCL_SIG, true);
  prv_configure_gpio(hal->sda_gpio, I2C0_SDA_SIG, true);

  /* Configure I2C controller: master mode, open-drain output */
  I2C_CTR = CTR_MS_MODE | CTR_SDA_FORCE_OUT | CTR_SCL_FORCE_OUT | CTR_CLK_EN;

  /* Clock configuration: use XTAL_CLK (40MHz), divider = 8 → 5MHz I2C_SCLK */
  I2C_CLK_CONF = (1 << 21)       /* I2C_SCLK_ACTIVE = enable */
               | (0 << 20)       /* I2C_SCLK_SEL = 0 = XTAL_CLK */
               | TIMING_SCLK_DIV_NUM;  /* I2C_SCLK_DIV_NUM [7:0] */

  /* Timing parameters (in I2C_SCLK cycles) */
  I2C_SCL_LOW_PERIOD = TIMING_SCL_LOW;
  I2C_SCL_HIGH_PERIOD = (TIMING_SCL_WAIT_HIGH << 9) | TIMING_SCL_HIGH;
  I2C_SDA_HOLD = TIMING_SDA_HOLD;
  I2C_SDA_SAMPLE = TIMING_SDA_SAMPLE;
  I2C_SCL_START_HOLD = TIMING_SCL_START_HOLD;
  I2C_SCL_RSTART_SETUP = TIMING_SCL_RSTART_SETUP;
  I2C_SCL_STOP_HOLD = TIMING_SCL_STOP_HOLD;
  I2C_SCL_STOP_SETUP = TIMING_SCL_STOP_SETUP;

  /* Noise filter: disable (external pull-ups handle signal integrity) */
  I2C_FILTER_CFG = 0;

  /* Timeout: enable, value = 16 → 2^16 = 65536 I2C_SCLK cycles ≈ 13ms */
  I2C_TO = (1 << 5) | 16;  /* TIME_OUT_EN | TIME_OUT_VALUE=16 */

  /* FIFO mode (not non-FIFO) — reset FIFOs */
  I2C_FIFO_CONF = (1 << 12) | (1 << 13);  /* TX_FIFO_RST | RX_FIFO_RST */
  I2C_FIFO_CONF = 0;  /* Clear resets, FIFO mode active */

  /* Synchronize configuration */
  I2C_CTR |= CTR_CONF_UPGATE;

  /* Disable all interrupts initially */
  I2C_INT_ENA = 0;
  I2C_INT_CLR = INT_ALL;

  /* Route I2C_EXT0 interrupt to chosen CPU interrupt line */
  I2C_EXT0_INT_MAP_REG = hal->cpu_int_line;
  CPU_INT_TYPE_REG |= (1u << hal->cpu_int_line);  /* level-triggered */
  CPU_INT_PRI_REG(hal->cpu_int_line) = hal->irq_priority;
  CPU_INT_CLEAR_REG = (1u << hal->cpu_int_line);
  CPU_INT_ENABLE_REG |= (1u << hal->cpu_int_line);

  return 0;
}

static void prv_enable(const struct pbl_i2c_bus *bus) {
  (void)bus;
  SYSTEM_PERIP_CLK_EN0 |= SYSTEM_I2C_EXT0_CLK_EN;
}

static void prv_disable(const struct pbl_i2c_bus *bus) {
  (void)bus;
  /* Keep clock on — no deep sleep management on ESP32-C3 yet */
}

static bool prv_is_busy(const struct pbl_i2c_bus *bus) {
  (void)bus;
  return (I2C_SR & (1 << 4)) != 0;  /* I2C_BUS_BUSY bit */
}

static void prv_abort_transfer(const struct pbl_i2c_bus *bus) {
  /* Reset the FSM */
  I2C_CTR |= CTR_FSM_RST;
  for (volatile int i = 0; i < 100; i++) {}

  /* Disable interrupts, clear pending */
  I2C_INT_ENA = 0;
  I2C_INT_CLR = INT_ALL;

  /* Reset FIFOs */
  I2C_FIFO_CONF = (1 << 12) | (1 << 13);
  I2C_FIFO_CONF = 0;

  /* Re-sync */
  I2C_CTR = CTR_MS_MODE | CTR_SDA_FORCE_OUT | CTR_SCL_FORCE_OUT | CTR_CLK_EN;
  I2C_CTR |= CTR_CONF_UPGATE;

}

static void prv_start_transfer(const struct pbl_i2c_bus *bus) {
  const struct pbl_i2c_transfer *transfer = &bus->state->transfer;
  uint8_t addr_byte;

  /* Reset FIFOs */
  I2C_FIFO_CONF = (1 << 12) | (1 << 13);
  I2C_FIFO_CONF = 0;

  /* Clear all interrupts */
  I2C_INT_CLR = INT_ALL;

  if (transfer->with_reg) {
    if (transfer->dir == PBL_I2C_READ) {
      /*
       * Write register address, then restart and read data:
       * CMD0: RSTART
       * CMD1: WRITE 2 bytes (addr+W, reg_addr) — ack_check_en=1
       * CMD2: RSTART
       * CMD3: WRITE 1 byte (addr+R) — ack_check_en=1
       * CMD4: READ (size-1) bytes — ACK
       * CMD5: READ 1 byte — NACK
       * CMD6: STOP
       */
      addr_byte = (uint8_t)(transfer->addr << 1);

      /* Write addr+W and register address into TX FIFO */
      I2C_DATA = addr_byte;           /* addr + W (bit0=0) */
      I2C_DATA = transfer->reg;

      I2C_COMD(0) = CMD_RSTART;
      I2C_COMD(1) = CMD_WRITE | CMD_ACK_CHECK_EN | 2;
      I2C_COMD(2) = CMD_RSTART;

      /* Write addr+R into TX FIFO */
      I2C_DATA = addr_byte | 1;       /* addr + R (bit0=1) */

      I2C_COMD(3) = CMD_WRITE | CMD_ACK_CHECK_EN | 1;

      if (transfer->size > 1) {
        I2C_COMD(4) = CMD_READ | CMD_ACK_VALUE_ACK | (transfer->size - 1);
        I2C_COMD(5) = CMD_READ | CMD_ACK_VALUE_NACK | 1;
        I2C_COMD(6) = CMD_STOP;
      } else {
        I2C_COMD(4) = CMD_READ | CMD_ACK_VALUE_NACK | 1;
        I2C_COMD(5) = CMD_STOP;
      }
    } else {
      /*
       * Write register address + data:
       * CMD0: RSTART
       * CMD1: WRITE (1 + 1 + size) bytes — addr+W, reg_addr, data...
       * CMD2: STOP
       */
      addr_byte = (uint8_t)(transfer->addr << 1);

      /* Fill TX FIFO: addr+W, register, data */
      I2C_DATA = addr_byte;
      I2C_DATA = transfer->reg;
      for (uint32_t i = 0; i < transfer->size && i < 30; i++) {
        I2C_DATA = transfer->data[i];
      }

      I2C_COMD(0) = CMD_RSTART;
      I2C_COMD(1) = CMD_WRITE | CMD_ACK_CHECK_EN | (2 + transfer->size);
      I2C_COMD(2) = CMD_STOP;
    }
  } else {
    /* NoRegisterAddress */
    addr_byte = (uint8_t)(transfer->addr << 1);

    if (transfer->dir == PBL_I2C_READ) {
      I2C_DATA = addr_byte | 1;

      I2C_COMD(0) = CMD_RSTART;
      I2C_COMD(1) = CMD_WRITE | CMD_ACK_CHECK_EN | 1;

      if (transfer->size > 1) {
        I2C_COMD(2) = CMD_READ | CMD_ACK_VALUE_ACK | (transfer->size - 1);
        I2C_COMD(3) = CMD_READ | CMD_ACK_VALUE_NACK | 1;
        I2C_COMD(4) = CMD_STOP;
      } else {
        I2C_COMD(2) = CMD_READ | CMD_ACK_VALUE_NACK | 1;
        I2C_COMD(3) = CMD_STOP;
      }
    } else {
      I2C_DATA = addr_byte;
      for (uint32_t i = 0; i < transfer->size && i < 31; i++) {
        I2C_DATA = transfer->data[i];
      }

      I2C_COMD(0) = CMD_RSTART;
      I2C_COMD(1) = CMD_WRITE | CMD_ACK_CHECK_EN | (1 + transfer->size);
      I2C_COMD(2) = CMD_STOP;
    }
  }

  /* Synchronize configuration */
  I2C_CTR |= CTR_CONF_UPGATE;

  /* Enable interrupts: transfer complete, NACK, timeout, arbitration lost */
  I2C_INT_ENA = INT_TRANS_COMPLETE | INT_NACK | INT_TIME_OUT | INT_ARB_LOST;

  /* Start transfer */
  I2C_CTR |= CTR_TRANS_START;
}

void pbl_i2c_esp32c3_irq_handler(const struct pbl_i2c_bus *bus) {
  uint32_t status = I2C_INT_STATUS;
  enum pbl_i2c_event event;

  /* Clear all pending interrupts */
  I2C_INT_CLR = INT_ALL;
  I2C_INT_ENA = 0;

  /* Clear the CPU interrupt pending bit */
  CPU_INT_CLEAR_REG = (1u << prv_i2c(bus)->cpu_int_line);

  if (status & INT_NACK) {
    event = PBL_I2C_EVENT_ERROR;
  } else if (status & (INT_TIME_OUT | INT_ARB_LOST)) {
    event = PBL_I2C_EVENT_ERROR;
  } else if (status & INT_TRANS_COMPLETE) {
    /* Read received data from RX FIFO if this was a read transfer */
    const struct pbl_i2c_transfer *transfer = &bus->state->transfer;
    if (transfer->dir == PBL_I2C_READ) {
      for (uint32_t i = 0; i < transfer->size; i++) {
        transfer->data[i] = (uint8_t)(I2C_DATA & 0xFF);
      }
    }
    event = PBL_I2C_EVENT_COMPLETE;
  } else {
    event = PBL_I2C_EVENT_ERROR;
  }


  // The switch, if one is due, is requested by whatever this woke and taken
  // on the way out of the trap.
  pbl_i2c_bus_event(bus, event);
}

const struct pbl_i2c_bus_ops pbl_i2c_esp32c3_ops = {
  .init = prv_init,
  .enable = prv_enable,
  .disable = prv_disable,
  .is_busy = prv_is_busy,
  .start_transfer = prv_start_transfer,
  .abort_transfer = prv_abort_transfer,
};
