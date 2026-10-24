/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C6 I2C HAL for PebbleOS
 *
 * Uses the ESP32-C6 hardware I2C controller (I2C_EXT0) in master mode
 * with FIFO data access and interrupt-driven completion.
 *
 * I2C0 base address: 0x60004000 (the C3's is 0x60013000)
 * GPIO matrix signals: SCL=53, SDA=54
 * Peripheral interrupt source: 29 (I2C_EXT0_INTR)
 * Clock: PCR_I2C0_CONF (clk_en bit 0, rst_en bit 1)
 */

#include <pbl/drivers/i2c/esp32c6.h>
#include "esp32c6_sleep.h"
#include <pbl/util/misc.h>

#include "system/passert.h"
#include <pbl/logging/logging.h>


/* ── I2C0 register base ──────────────────────────────────────────── */

/* Register offsets inside the block are the C3's -- checked against the PAC's
 * i2c0 register block, SCL_LOW_PERIOD at 0x00 through SDA_HOLD at 0x30 -- but
 * the block itself moves from 0x60013000 to 0x60004000. */
#define I2C0_BASE               0x60004000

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
/*
 * Bit 10, not the C3's 12. On this part bit 12 is slv_tx_auto_start_en, so the
 * old value never reset the SCL state machine and instead enabled a slave-mode
 * feature. The consequence is not subtle: the first transaction that fails
 * leaves the FSM parked mid-clock -- SR reporting BUS_BUSY with
 * scl_main_state_last stuck at 4 -- and because nothing ever resets it, every
 * transaction afterwards times out. The bus looked dead while both pads sat
 * high.
 */
#define CTR_FSM_RST             (1 << 10)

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

/* ── Interrupt bits (ESP32-C6 TRM §11.6, I2C_INT_STATUS_REG) ────── */

#define INT_END_DETECT         (1 << 3)
#define INT_ARB_LOST           (1 << 5)
#define INT_TRANS_COMPLETE     (1 << 7)
#define INT_TIME_OUT           (1 << 8)
#define INT_NACK               (1 << 10)
#define INT_ALL                0x7FFFF

/* ── GPIO matrix / peripheral clock ──────────────────────────────── */

/* GPIO moves to 0x60091000 and IO_MUX to 0x60090000. Every offset within them
 * is unchanged: FUNC_IN_SEL_CFG at 0x154, FUNC_OUT_SEL_CFG at 0x554,
 * ENABLE_W1TS at 0x24 and the per-pin array at 0x74, all confirmed against the
 * PAC's gpio register block.
 *
 * The offsets carry over but FUNC_IN_SEL_CFG's fields do not. This part has
 * more GPIOs than the C3, so in_sel grew a bit and everything above it moved
 * up one: in_sel is 0:5 rather than 0:4, in_inv_sel is 6 rather than 5, and
 * sig_in_sel is 7 rather than 6. FUNC_OUT_SEL_CFG is unaffected -- out_sel is
 * 0:7 on both. */
#define GPIO_FUNC_IN_SEL_CFG(n)  (*(volatile uint32_t *)(0x60091154 + (n) * 4))
#define GPIO_SIG_IN_SEL          (1u << 7)  /* take the signal from the matrix */
#define GPIO_FUNC_OUT_SEL_CFG(n) (*(volatile uint32_t *)(0x60091554 + (n) * 4))
#define GPIO_ENABLE_W1TS         (*(volatile uint32_t *)0x60091024)
#define IO_MUX_REG(n)            (*(volatile uint32_t *)(0x60090004 + (n) * 4))
#define GPIO_PIN_REG(n)          (*(volatile uint32_t *)(0x60091074 + (n) * 4))

/* GPIO matrix signal indices, from esp-hal's
 * esp-metadata/devices/esp32c6/gpio.toml. The C3 numbers these 53 and 54. */
#define I2C0_SCL_SIG            45
#define I2C0_SDA_SIG            46

/* Clock/reset control: one PCR register per peripheral rather than one bit
 * each in a shared SYSTEM word. I2C0_CONF is at PCR + 0x20. */
#define PCR_I2C0_CONF           (*(volatile uint32_t *)(0x60096000 + 0x0020))
#define PCR_CLK_EN              (1u << 0)
#define PCR_RST_EN              (1u << 1)

/*
 * The I2C function clock. On the C3 the divider, source select and enable live
 * in the I2C block's own CLK_CONF; on this part they are in PCR, and the field
 * positions are different too. Writing the C3's register left PCR's div_num at
 * zero, so the source ran at the full 40 MHz XTAL and SCL came out around
 * 1.1 MHz -- past this bus's 400 kHz ceiling, so the FT3168 never acknowledged
 * anything and every transaction ended in TIME_OUT with NACK clear.
 *
 * Layout per the PAC: div_a [5:0], div_b [11:6], div_num [19:12], sel bit 20
 * (0 = XTAL), en bit 22. Divider is div_num + 1, as IDF's
 * i2c_ll_master_set_bus_timing() writes clkm_div - 1.
 */
#define PCR_I2C_SCLK_CONF       (*(volatile uint32_t *)(0x60096000 + 0x0024))
#define PCR_I2C_SCLK_DIV_NUM_S  12
#define PCR_I2C_SCLK_DIV_NUM_M  (0xFFu << PCR_I2C_SCLK_DIV_NUM_S)
#define PCR_I2C_SCLK_DIV_A_M    (0x3Fu << 0)
#define PCR_I2C_SCLK_DIV_B_M    (0x3Fu << 6)
#define PCR_I2C_SCLK_SEL_XTAL   (0u << 20)
#define PCR_I2C_SCLK_SEL_M      (1u << 20)
#define PCR_I2C_SCLK_EN         (1u << 22)

/* The matrix holds only the source map. I2C_EXT0 is source 50 here, not the
 * C3's 29 -- the peripheral sources are renumbered wholesale on this part. */
#define INTMTX_BASE             0x60010000
#define I2C_EXT0_INT_SRC        50
#define I2C_EXT0_INT_MAP_REG    (*(volatile uint32_t *)(INTMTX_BASE + I2C_EXT0_INT_SRC * 4))

/* Enable, type, clear and priority are in PLIC_MX, in the core-local window.
 * The C3's INTMTX + 0x104..0x114 offsets land inside this part's source map. */
#define PLIC_MX_BASE            0x20001000
#define CPU_INT_ENABLE_REG      (*(volatile uint32_t *)(PLIC_MX_BASE + 0x00))
#define CPU_INT_TYPE_REG        (*(volatile uint32_t *)(PLIC_MX_BASE + 0x04))
#define CPU_INT_CLEAR_REG       (*(volatile uint32_t *)(PLIC_MX_BASE + 0x08))
#define CPU_INT_PRI_REG(n)      (*(volatile uint32_t *)(PLIC_MX_BASE + 0x10 + (n) * 4))

/*
 * mxint_clear is level-held on this part, not write-1-to-clear as the C3's
 * equivalent is: a bit left set holds that line cleared and it never becomes
 * pending again. Observed on hardware -- the I2C driver's bare assignment left
 * bit 10 standing in the register. So every clear is a pulse.
 */
#define CPU_INT_CLEAR_PULSE(line)        \
  do {                                   \
    CPU_INT_CLEAR_REG |= (1u << (line)); \
    CPU_INT_CLEAR_REG &= ~(1u << (line));\
  } while (0)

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
  /*
   * Select the GPIO-matrix function, unconditionally.
   *
   * This used to run only for pins 4, 5, 6, 7 and 10 -- a list of the pins the
   * C3 board happened to use, where SDA is 4 and SCL is 5. On this board SCL is
   * 7, which is in that list by coincidence, and SDA is 8, which is not: SCL
   * came up on the matrix and SDA stayed on IO_MUX function 0, so the
   * peripheral could drive the clock but never pull the data line down. The bus
   * then sat with BUS_BUSY asserted and a byte stuck in the TX FIFO forever,
   * while both pads read high because the external pull-ups were doing all the
   * work.
   *
   * There is no pin for which this is wrong: every pin this function touches is
   * being routed through the matrix by the lines below, and that is exactly what
   * MCU_SEL = 1 selects.
   */
  IO_MUX_REG(gpio) = (IO_MUX_REG(gpio) & ~(7u << 12)) | (1u << 12);

  /* Configure pad as open-drain with pull-up */
  GPIO_PIN_REG(gpio) |= (1 << 2);  /* pad_driver = open-drain */
  IO_MUX_REG(gpio) |= (1 << 8);    /* FUN_PU = pull-up enable */
  IO_MUX_REG(gpio) &= ~(1 << 7);   /* FUN_PD = pull-down disable */

  /* Route via GPIO matrix: output + input */
  GPIO_FUNC_OUT_SEL_CFG(gpio) = signal;
  GPIO_ENABLE_W1TS = (1u << gpio);

  /* Input: connect GPIO pin to peripheral signal */
  /*
   * sig_in_sel is bit 7 here, not the C3's bit 6. Writing the C3 value set
   * in_inv_sel instead and left sig_in_sel clear, so the peripheral read SCL
   * and SDA inverted and off the pad rather than the matrix. The output side
   * was fine -- a START went out on the wire -- but the controller saw its own
   * SCL high as low, so the SCL state machine parked in its positive-edge
   * state until scl_st_to and scl_main_st_to fired, every single transaction.
   */
  GPIO_FUNC_IN_SEL_CFG(signal) = GPIO_SIG_IN_SEL | gpio;
}

/* ── Bus operations ──────────────────────────────────────────────── */

static const struct pbl_i2c_esp32c6 *prv_i2c(const struct pbl_i2c_bus *bus) {
  return container_of(bus, const struct pbl_i2c_esp32c6, bus);
}

static int prv_init(const struct pbl_i2c_bus *bus) {
  const struct pbl_i2c_esp32c6 *hal = prv_i2c(bus);

  /* Enable the peripheral clock and clear its reset */
  PCR_I2C0_CONF = (PCR_I2C0_CONF | PCR_CLK_EN) & ~PCR_RST_EN;

  /* Brief reset pulse */
  PCR_I2C0_CONF |= PCR_RST_EN;
  for (volatile int i = 0; i < 100; i++) {}
  PCR_I2C0_CONF &= ~PCR_RST_EN;

  /* Configure GPIO pins for I2C */
  prv_configure_gpio(hal->scl_gpio, I2C0_SCL_SIG, true);
  prv_configure_gpio(hal->sda_gpio, I2C0_SDA_SIG, true);

  /* Configure I2C controller: master mode, open-drain output */
  I2C_CTR = CTR_MS_MODE | CTR_SDA_FORCE_OUT | CTR_SCL_FORCE_OUT | CTR_CLK_EN;

  /* Clock configuration: XTAL_CLK (40 MHz), divider 8 -> 5 MHz I2C_SCLK.
   * This is PCR's register on this part, not the I2C block's. The fractional
   * divider fields are cleared: IDF sets div_a and div_b to zero too, as
   * nothing here needs them. */
  {
    uint32_t sclk = PCR_I2C_SCLK_CONF;
    sclk &= ~(PCR_I2C_SCLK_DIV_NUM_M | PCR_I2C_SCLK_DIV_A_M |
              PCR_I2C_SCLK_DIV_B_M | PCR_I2C_SCLK_SEL_M);
    sclk |= ((uint32_t)TIMING_SCLK_DIV_NUM << PCR_I2C_SCLK_DIV_NUM_S) |
            PCR_I2C_SCLK_SEL_XTAL | PCR_I2C_SCLK_EN;
    PCR_I2C_SCLK_CONF = sclk;
  }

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
  /* Clear for level-triggered. The forked C3 drivers disagree about this bit:
   * this one set it and called the result level-triggered, while
   * drivers/exti/esp32c6.c clears it for the same intent. Clearing matches
   * esp32c6_intr_alloc(), which sets the bit only when asked for edge, and
   * the ESP-IDF convention of 1 = edge.
   * TODO: the PAC does not document MXINT_TYPE's polarity. Confirm against the
   * TRM; if it is inverted, both drivers and intr.c flip together. */
  CPU_INT_TYPE_REG &= ~(1u << hal->cpu_int_line);
  CPU_INT_PRI_REG(hal->cpu_int_line) = hal->irq_priority;
  CPU_INT_CLEAR_PULSE(hal->cpu_int_line);
  CPU_INT_ENABLE_REG |= (1u << hal->cpu_int_line);

  return 0;
}

static void prv_enable(const struct pbl_i2c_bus *bus) {
  (void)bus;
  PCR_I2C0_CONF |= PCR_CLK_EN;
  /* The transfer completes on an interrupt, which cannot end a light sleep. */
  esp32c6_sleep_inhibit(Esp32c6SleepInhibitI2c, true);
}

static void prv_disable(const struct pbl_i2c_bus *bus) {
  (void)bus;
  /* The clock stays on; only the sleep inhibit is released. */
  esp32c6_sleep_inhibit(Esp32c6SleepInhibitI2c, false);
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

void pbl_i2c_esp32c6_irq_handler(const struct pbl_i2c_bus *bus) {
  uint32_t status = I2C_INT_STATUS;
  enum pbl_i2c_event event;

  /* Clear all pending interrupts */
  I2C_INT_CLR = INT_ALL;
  I2C_INT_ENA = 0;

  /* Clear the CPU interrupt pending bit */
  CPU_INT_CLEAR_PULSE(prv_i2c(bus)->cpu_int_line);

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

const struct pbl_i2c_bus_ops pbl_i2c_esp32c6_ops = {
  .init = prv_init,
  .enable = prv_enable,
  .disable = prv_disable,
  .is_busy = prv_is_busy,
  .start_transfer = prv_start_transfer,
  .abort_transfer = prv_abort_transfer,
};
