/* SPDX-FileCopyrightText: 2026 Te-Dua */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C6 startup code for PebbleOS (Direct Boot mode)
 *
 * The ESP32-C6 ROM maps 4MB of SPI flash to 0x42000000 and jumps to
 * offset 8 when it finds the magic word 0xaedb041d repeated twice at
 * flash offset 0. No second-stage bootloader is needed.
 *
 * This startup code:
 *  1. Disables the three watchdog timers (TIMG0 WDT, RTC WDT, Super WDT)
 *  2. Enables peripheral clocks (UART0, SYSTIMER)
 *  3. Copies .data from flash to DRAM
 *  4. Zeros .bss
 *  5. Sets mtvec to FreeRTOS trap handler
 *  6. Calls main()
 */

#include "pbl/kernel/thread.h"
#include <stdbool.h>
#include <stdint.h>

#include <pbl/drivers/timer.h>
#include <pbl/drivers/watchdog.h>
#include <pbl/drivers/watchdog/esp32c6.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/time.h>
#include <pbl/util/math.h>
#include <pbl_arch_cycle.h>
#include <string.h>

#include <pbl/kernel/compiler.h>

/* SYSTIMER clock is 16MHz; FreeRTOS tick is 1kHz → period = 16000 ticks */
#define SYSTIMER_HZ 16000000u

/*
 * SYSTIMER_CONF bit assignments (from ESP-IDF systimer_reg.h v5):
 *   bit 31 = clk_en
 *   bit 30 = timer_unit0_work_en  (ROM sets this — UNIT0 runs from boot)
 *   bit 29 = timer_unit1_work_en
 *   bit 24 = target0_work_en  (enable TARGET0 comparator)
 *   bit 23 = target1_work_en
 *   bit 22 = target2_work_en
 */

/* ── ESP32-C6 register addresses ─────────────────────────────────── */

/*
 * Taken from the esp32c6 PAC, not from the C3 file this was forked from.
 * Almost none of the C3's addresses survive: the whole RTC_CNTL block is gone
 * on this part, replaced by PMU / LP_WDT / LP_CLKRST, and the SYSTEM block's
 * one-bit-per-peripheral clock registers are replaced by PCR's one
 * configuration register per peripheral.
 */

#include "esp32c6_regs.h"

/* Timer group watchdogs. The register offsets within a timer group are the
 * same as the C3's -- WDTCONFIG0 at 0x48, WDTWPROTECT at 0x64 -- but both
 * groups move: 0x6001F000/0x60020000 becomes 0x60008000/0x60009000. */
#define TIMG0_WDTCONFIG0_REG   ESP32C6_REG32(ESP32C6_TIMG0_BASE + 0x0048)
#define TIMG0_WDTWPROTECT_REG  ESP32C6_REG32(ESP32C6_TIMG0_BASE + 0x0064)
#define TIMG1_WDTCONFIG0_REG   ESP32C6_REG32(ESP32C6_TIMG1_BASE + 0x0048)
#define TIMG1_WDTWPROTECT_REG  ESP32C6_REG32(ESP32C6_TIMG1_BASE + 0x0064)

/*
 * The RTC watchdog and the super watchdog live in LP_WDT here, not in
 * RTC_CNTL, and their offsets inside that block bear no relation to the C3's.
 *
 * The super watchdog's disable bit is still bit 30, but its auto-feed bit is
 * 18 on this part where the C3 has 31. Writing the C3's (1<<30)|(1<<31) would
 * set bit 31 of a reserved field and leave auto-feed off -- a watch that
 * reboots a few seconds into boot for no visible reason.
 */
#define LP_WDT_WDTCONFIG0      ESP32C6_REG32(ESP32C6_LP_WDT_BASE + 0x0000)
#define LP_WDT_WDTFEED         ESP32C6_REG32(ESP32C6_LP_WDT_BASE + 0x0014)
#define LP_WDT_WDTWPROTECT     ESP32C6_REG32(ESP32C6_LP_WDT_BASE + 0x0018)
#define LP_WDT_SWD_CONF        ESP32C6_REG32(ESP32C6_LP_WDT_BASE + 0x001C)
#define LP_WDT_SWD_WPROTECT    ESP32C6_REG32(ESP32C6_LP_WDT_BASE + 0x0020)

#define LP_WDT_WPROTECT_KEY    0x50D83AA1
/* The C3 and S3 unlock the super watchdog with 0x8F1D312A; this part takes the
 * same key as the RTC watchdog (esp-hal rtc_cntl Swd::set_write_protection).
 * With the C3 key every write to SWD_CONF was ignored. */
#define LP_WDT_SWD_WPROTECT_KEY 0x50D83AA1
#define LP_WDT_SWD_DISABLE     (1u << 30)
#define LP_WDT_SWD_AUTO_FEED_EN (1u << 18)

/*
 * PCR: one configuration register per peripheral, each with clk_en in bit 0
 * and rst_en in bit 1. This replaces the C3's SYSTEM_PERIP_CLK_EN0 /
 * SYSTEM_PERIP_RST_EN0 pair, where every peripheral was one bit in a shared
 * word. Offsets are from the PAC's register block; the sub-blocked ones
 * (UART, TIMERGROUP) are 0x0C apart.
 */
#define PCR_CONF(off)          ESP32C6_REG32(ESP32C6_PCR_BASE + (off))
#define PCR_CLK_EN             (1u << 0)
#define PCR_RST_EN             (1u << 1)

#define PCR_CPU_WAITI_CONF     PCR_CONF(0x114)
#define PCR_CPU_WAIT_MODE_FORCE_ON (1u << 3)
#define PCR_UART0_CONF         PCR_CONF(0x000)
#define PCR_UART1_CONF         PCR_CONF(0x00C)
#define PCR_I2C0_CONF          PCR_CONF(0x020)
#define PCR_LEDC_CONF          PCR_CONF(0x034)
#define PCR_TIMERGROUP0_CONF   PCR_CONF(0x03C)
#define PCR_TIMERGROUP1_CONF   PCR_CONF(0x048)
#define PCR_SYSTIMER_CONF      PCR_CONF(0x054)
#define PCR_USB_DEVICE_CONF    PCR_CONF(0x08C)
#define PCR_INTMTX_CONF        PCR_CONF(0x090)
#define PCR_GDMA_CONF          PCR_CONF(0x0BC)
#define PCR_SPI2_CONF          PCR_CONF(0x0C0)

/*
 * The clock tree. The C3 switches the CPU through SYSTEM_CPU_PER_CONF's
 * CPUPERIOD_SEL and SYSTEM_SYSCLK_CONF's SOC_CLK_SEL; neither register exists
 * here. PCR_SYSCLK_CONF carries SOC_CLK_SEL in bits [17:16] -- not [11:10] --
 * and the divider that used to be PRE_DIV_CNT is now split into ls_div_num
 * [7:0] and hs_div_num [15:8], with the CPU's own divider in a separate
 * register.
 */
#define PCR_SYSCLK_CONF        PCR_CONF(0x110)
#define PCR_SYSCLK_SOC_CLK_SEL_SHIFT 16
#define PCR_SYSCLK_SOC_CLK_SEL_MASK  (0x3u << PCR_SYSCLK_SOC_CLK_SEL_SHIFT)
#define PCR_SYSCLK_SOC_CLK_SEL_XTAL  (0x0u << PCR_SYSCLK_SOC_CLK_SEL_SHIFT)
#define PCR_SYSCLK_SOC_CLK_SEL_PLL   (0x1u << PCR_SYSCLK_SOC_CLK_SEL_SHIFT)
#define PCR_CPU_FREQ_CONF      PCR_CONF(0x118)
#define PCR_CPU_HS_DIV_NUM_SHIFT 8
#define PCR_CPU_HS_DIV_NUM_MASK  (0xFFu << PCR_CPU_HS_DIV_NUM_SHIFT)

/* USB Serial/JTAG controller -- used for debug output over USB. Offsets within
 * the block are the C3's; the base moves from 0x60043000 to 0x6000F000. */
#define USB_SERIAL_JTAG_EP1      ESP32C6_REG32(ESP32C6_USB_DEVICE_BASE + 0x00)
#define USB_SERIAL_JTAG_EP1_CONF ESP32C6_REG32(ESP32C6_USB_DEVICE_BASE + 0x04)
#define USB_SERIAL_JTAG_CONF0    ESP32C6_REG32(ESP32C6_USB_DEVICE_BASE + 0x18)
#define USB_SERIAL_JTAG_WR_DONE    (1 << 0)
#define USB_SERIAL_JTAG_DATA_FREE  (1 << 1)
#define USB_SERIAL_JTAG_DP_PULLUP      (1 << 7)
#define USB_SERIAL_JTAG_USB_PAD_ENABLE (1 << 13)

/* ── BBPLL ───────────────────────────────────────────────────────────
 *
 * The C3 file carries a prv_enable_bbpll() here that powers the PLL up through
 * RTC_CNTL_OPTIONS0 and programs it over the internal analog I2C bus with the
 * ROM's rom_i2c_writeReg helpers. It is marked unused there -- the ROM has
 * already started the PLL by the time direct boot reaches us -- and every
 * register it touches belongs to a block this part does not have: RTC_CNTL is
 * gone, and the analog master moved from 0x6000E040 to I2C_ANA_MST.
 *
 * Deleted rather than ported. Porting dead code by guesswork only creates a
 * trap for whoever reaches for it later.
 */

/* ── ESP32-C6 SYSTIMER register definitions ──────────────────────── */

/* SYSTIMER registers — offsets from ESP-IDF soc/esp32c6/include/soc/systimer_reg.h v5.2.5 */
/* 0x6000A000 on this part, not the C3's 0x60023000 -- that address is AES
 * here, so arming the tick there would write into the crypto block. */
#define SYSTIMER_BASE_ADDR      0x6000A000
#define SYSTIMER_CONF_REG       (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x00))
#define SYSTIMER_UNIT0_OP       (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x04))
#define SYSTIMER_UNIT1_OP       (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x08))
/* UNIT1_OP: bit 30 = UPDATE (trigger snapshot), bit 29 = VALUE_VALID */
#define SYSTIMER_TARGET0_HI_REG (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x1C))
#define SYSTIMER_TARGET0_LO_REG (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x20))
#define SYSTIMER_TARGET0_CONF_R (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x34))
/* TARGET0_CONF: bit 31=unit_sel (0=unit0,1=unit1), bit 30=period_mode (0=alarm,1=period) */
#define SYSTIMER_UNIT0_VAL_HI   (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x40))
#define SYSTIMER_UNIT0_VAL_LO   (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x44))
/* UNIT1's value registers are at 0x48/0x4c on this part. The C3's 0x38/0x3c
 * are target_conf[1] and target_conf[2] here, so those offsets would read a
 * comparator's mode register and call it a timestamp. */
#define SYSTIMER_UNIT1_VAL_HI   (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x48))
#define SYSTIMER_UNIT1_VAL_LO   (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x4C))
#define SYSTIMER_COMP0_LOAD_REG (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x50))
#define SYSTIMER_INT_ENA_REG    (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x64))
#define SYSTIMER_INT_RAW_REG    (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x68))
#define SYSTIMER_INT_CLR_REG    (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x6C))

/* Interrupt matrix and PLIC registers */
/*
 * The matrix holds only the source map here: base + src * 4, with the source
 * map array running to +0x134. Enable, type, clear, priority and threshold all
 * live in PLIC_MX instead -- and at 0x2000_1000, in the core-local window
 * rather than the peripheral one. The C3's INTMTX + 0x104..0x194 offsets land
 * inside this part's source map, so routing a line through them would rewrite
 * other peripherals' routing instead of enabling anything.
 *
 * SYSTIMER_TARGET0 is source 57 here, not the C3's 37. The peripheral source
 * numbering is renumbered wholesale on this part (GPIO 16 -> 30, I2C_EXT0
 * 29 -> 50), so the matrix offset is 57 * 4 = 0xe4 rather than 0x94. Values
 * from the PAC's Interrupt enum.
 */
#define SYSTIMER_TARGET0_INT_SRC     57
#define SYSTIMER_TARGET0_INT_MAP_REG ESP32C6_REG32(ESP32C6_INTMTX_BASE + SYSTIMER_TARGET0_INT_SRC * 4)
#define CPU_INT_ENABLE_REG           ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x00)
#define CPU_INT_TYPE_REG             ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x04)
#define CPU_INT_CLEAR_REG            ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x08)
#define CPU_INT_EMIP_STATUS_REG      ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x0C)
#define CPU_INT_THRESH_REG           ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x90)
#define CPU_INT_PRI_REG(n)           ESP32C6_REG32(ESP32C6_PLIC_MX_BASE + 0x10 + (n) * 4)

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

/*
 * The tick cannot keep the C3's line 7, and it cannot have 8 either: lines 3,
 * 4, 7 and 8 do not deliver on this part. That is measured rather than assumed
 * -- see the comment in soc/esp32c6/intr.c -- and it is what made the first
 * flashed build boot into an idle loop with a frozen s_ticks. GPIO takes 9,
 * I2C 10, the tick 11. intr.c, idle.c, drivers/exti and the board file all
 * have to agree.
 */
#define SYSTIMER_CPU_INT_LINE        11

static void prv_early_puts(const char *s);

/*
 * Configure SYSTIMER and enable the tick interrupt.
 * Called from launcher_main_loop() with FreeRTOS tasks already running
 * (mstatus.MIE=1). The SYSTIMER interrupt is routed to CPU interrupt line 7
 * and handled by prv_systick_isr in portASM.S (at vector table offset 0x1c).
 */
static uint64_t prv_systimer_now(void) {
  SYSTIMER_UNIT0_OP = (1u << 30);
  for (int i = 0; i < 100 && !(SYSTIMER_UNIT0_OP & (1u << 29)); i++) {
  }
  uint32_t hi = SYSTIMER_UNIT0_VAL_HI;
  uint32_t lo = SYSTIMER_UNIT0_VAL_LO;
  return ((uint64_t)hi << 32) | lo;
}

uint64_t esp32c6_systimer_now(void) { return prv_systimer_now(); }

/* ── System timer ────────────────────────────────────────────────
 *
 * UNIT0 is the kernel's clock source: 16 MHz, free running from ROM boot, and
 * moved on by esp-hal across a light sleep, which stops it with the PLL. Its
 * low 32 bits wrap every 268 s; the kernel extends them. TARGET0 is the clock
 * event, an alarm compared against UNIT0 that fires once per set_next().
 */

//! Where the pending event is due, for a light sleep to wake up by.
static uint64_t s_event_at;

static uint32_t prv_cs_read(const struct pbl_clocksource *cs) {
  return (uint32_t)prv_systimer_now();
}

/* Closest an alarm is set, 10 us. The comparator fires only when the counter
 * reaches the target, so a target the counter passes before the load takes
 * effect never fires: the tick stops, and nothing sleeping wakes again. */
#define SYSTIMER_ALARM_MARGIN 160u

static void prv_load_target(uint64_t target) {
  s_event_at = target;
  SYSTIMER_TARGET0_HI_REG = (uint32_t)(target >> 32);
  SYSTIMER_TARGET0_LO_REG = (uint32_t)target;
  SYSTIMER_COMP0_LOAD_REG = 1;
}

//! Loads @p target, moved on until it is still ahead once loaded, unless it has fired.
static void prv_arm_target(uint64_t target) {
  prv_load_target(target);
  for (;;) {
    if (SYSTIMER_INT_RAW_REG & (1u << 0)) {
      break;
    }
    const uint64_t now = prv_systimer_now();
    if ((int64_t)(target - now) > 0) {
      break;
    }
    target = now + SYSTIMER_ALARM_MARGIN;
    prv_load_target(target);
  }
}

static void prv_ce_set_next(const struct pbl_clockevent *ce, uint32_t delta) {
  prv_arm_target(prv_systimer_now() + PBL_MAX(delta, SYSTIMER_ALARM_MARGIN));
  SYSTIMER_INT_ENA_REG = (1u << 0);
}

/* A light sleep ends with esp-hal loading UNIT0 with the time slept, which can
 * step it past the target without reaching it, and the alarm never fires. Fire
 * it now instead. Called with interrupts masked. */
void esp32c6_systimer_resume(void) {
  if (!(SYSTIMER_INT_ENA_REG & (1u << 0)) || (SYSTIMER_INT_RAW_REG & (1u << 0)) ||
      s_event_at == UINT64_MAX) {
    return;
  }
  if ((int64_t)(s_event_at - prv_systimer_now()) <= 0) {
    prv_arm_target(s_event_at);
  }
}

static void prv_ce_shutdown(const struct pbl_clockevent *ce) {
  SYSTIMER_INT_ENA_REG = 0;
  s_event_at = UINT64_MAX;
}

uint64_t esp32c6_systimer_event_in_us(void) {
  const uint64_t now = prv_systimer_now();
  return (s_event_at > now) ? (s_event_at - now) / (SYSTIMER_HZ / 1000000u) : 0;
}

void esp32c6_systimer_state(struct esp32c6_tick_state *state) {
  extern pbl_tick_t timeout_ticks_until_next(void);

  *state = (struct esp32c6_tick_state){
    .now = prv_systimer_now(),
    .event_at = s_event_at,
    .target = ((uint64_t)SYSTIMER_TARGET0_HI_REG << 32) | SYSTIMER_TARGET0_LO_REG,
    .int_ena = SYSTIMER_INT_ENA_REG,
    .int_raw = SYSTIMER_INT_RAW_REG,
    .line_enable = CPU_INT_ENABLE_REG,
    .line_pending = CPU_INT_EMIP_STATUS_REG,
    .ticks = (uint32_t)pbl_uptime_ticks(),
    .next_ticks = timeout_ticks_until_next(),
  };
}

struct esp32c6_tick_rescue g_esp32c6_tick_rescue PBL_SECTION(".noinit");

/* Late enough that the alarm's interrupt would have been taken by now: idle
 * runs with interrupts open between its passes. */
#define SYSTIMER_OVERDUE (SYSTIMER_HZ / 500u)

bool esp32c6_systimer_rescue(void) {
  if (!(SYSTIMER_INT_ENA_REG & (1u << 0)) || s_event_at == UINT64_MAX) {
    return false;
  }
  const uint64_t now = prv_systimer_now();
  if ((int64_t)(now - s_event_at) < (int64_t)SYSTIMER_OVERDUE) {
    return false;
  }

  if (g_esp32c6_tick_rescue.magic != ESP32C6_TICK_RESCUE_MAGIC) {
    g_esp32c6_tick_rescue = (struct esp32c6_tick_rescue){.magic = ESP32C6_TICK_RESCUE_MAGIC};
  }
  if (g_esp32c6_tick_rescue.count++ == 0) {
    g_esp32c6_tick_rescue.first_uptime_s = (uint32_t)(now / SYSTIMER_HZ);
    esp32c6_systimer_state(&g_esp32c6_tick_rescue.first);
  }

  /* Start over from a clean edge: a fresh alarm just ahead. */
  CPU_INT_CLEAR_PULSE(SYSTIMER_CPU_INT_LINE);
  SYSTIMER_INT_CLR_REG = (1u << 0);
  prv_arm_target(prv_systimer_now() + SYSTIMER_ALARM_MARGIN);
  return true;
}

#ifdef CONFIG_SHELL
void esp32c6_systimer_lose_alarm(void) {
  pbl_irq_lock();
  /* The alarm 3 ms overdue and not coming for 10 s: what the kernel sees in
   * the field hangs. Idle's next pass has to catch it. */
  prv_load_target(prv_systimer_now() + 10u * SYSTIMER_HZ);
  s_event_at = prv_systimer_now() - 3u * (SYSTIMER_HZ / 1000u);
  pbl_irq_unlock();
}
#endif

static int prv_timer_init(const struct pbl_device *dev);

static const struct pbl_clocksource_ops s_cs_ops = {
  .read = prv_cs_read,
};

static const struct pbl_clockevent_ops s_ce_ops = {
  .set_next = prv_ce_set_next,
  .shutdown = prv_ce_shutdown,
};

PBL_DEVICE_STATE_DEFINE(s_systimer_cs);
static const struct pbl_clocksource s_systimer_cs =
    PBL_CLOCKSOURCE_INIT(s_systimer_cs, "systimer", prv_timer_init, nullptr, &s_cs_ops, 32);

PBL_DEVICE_STATE_DEFINE(s_systimer_ce);
static const struct pbl_clockevent s_systimer_ce =
    PBL_CLOCKEVENT_INIT(s_systimer_ce, "systimer", prv_timer_init, nullptr, &s_ce_ops,
                        SYSTIMER_ALARM_MARGIN, 1u << 31);

const struct pbl_clocksource *const pbl_system_clocksource = &s_systimer_cs;
const struct pbl_clockevent *const pbl_system_clockevent = &s_systimer_ce;

void esp32c6_systimer_isr(void) {
  /* The line's latched edge first: an alarm that fires after the source is
   * cleared then leaves an edge behind. The other order can wipe that edge,
   * and INT_RAW, left set, never rises again, so the tick stops for good. */
  CPU_INT_CLEAR_PULSE(SYSTIMER_CPU_INT_LINE);
  SYSTIMER_INT_CLR_REG = (1u << 0);
  pbl_clockevent_handler(&s_systimer_ce);
}

// Both devices share the timer.
static int prv_timer_init(const struct pbl_device *dev) {
  static bool s_started;

  if (!s_started) {
    s_started = true;

    extern void esp32c6_intr_init(void);
    esp32c6_intr_init();

    /* Gate the CPU clock while it sits in wfi; the reset default keeps it
     * running. Done here rather than at reset so the boot stays debuggable. */
    PCR_CPU_WAITI_CONF &= ~PCR_CPU_WAIT_MODE_FORCE_ON;

    /* Open the clock gate (bit 31); UNIT0 (bit 30) is already running from
     * ROM, so |= keeps it going. */
    SYSTIMER_CONF_REG |= (1u << 31);

    /* TARGET0 in alarm mode against UNIT0, its interrupt off until armed. */
    SYSTIMER_TARGET0_CONF_R = 0;
    SYSTIMER_INT_ENA_REG = 0;
    SYSTIMER_CONF_REG |= (1u << 24); /* target0_work_en */
    s_event_at = UINT64_MAX;

    /* Route the edge-triggered TARGET0 source to its CPU line, priority 1. */
    SYSTIMER_TARGET0_INT_MAP_REG = SYSTIMER_CPU_INT_LINE;
    CPU_INT_TYPE_REG |= (1u << SYSTIMER_CPU_INT_LINE);
    CPU_INT_PRI_REG(SYSTIMER_CPU_INT_LINE) = 1;
    CPU_INT_THRESH_REG = 0;
    SYSTIMER_INT_CLR_REG = (1u << 0);
    CPU_INT_CLEAR_PULSE(SYSTIMER_CPU_INT_LINE);
    CPU_INT_ENABLE_REG |= (1u << SYSTIMER_CPU_INT_LINE);
    __asm volatile("fence" ::: "memory");
  }

  if (dev == &s_systimer_cs.dev) {
    pbl_clocksource_set_hz(&s_systimer_cs, SYSTIMER_HZ);
  } else {
    pbl_clockevent_set_hz(&s_systimer_ce, SYSTIMER_HZ);
  }

  return 0;
}

/* ── Linker-defined symbols ──────────────────────────────────────── */

extern uint8_t __data_load_start[];
extern uint8_t __data_start[];
extern uint8_t __data_end[];
extern uint8_t __dram1_load_start[];
extern uint8_t __dram1_start[];
extern uint8_t __dram1_size[];
extern uint8_t __iram_load_start[];
extern uint8_t __iram_data_start[];
extern uint8_t __iram_size[];
extern uint8_t __bss_start[];
extern uint8_t __bss_end[];
extern uint8_t _estack[];

extern int main(void);
/* The kernel's trap vector table; see kernel/arch/riscv/context.S. */
extern char pbl_riscv_vectors[];
void __attribute__((noreturn)) prv_esp32c6_exception_handler(void);

/* ── Exception handler (called from TIMER_CMP_INT on non-interrupt traps) ── */

/* The kernel's arch backend calls this for any synchronous exception; it
 * overrides the weak stub in kernel/arch/riscv/arch.c, which only spins. */
// The kernel's C entry, which starts main() in the KernelMain thread.
void kernel_init(int (*entry)(void));

// The reset path sets up the clocks, flash, BSS and vectors before kernel_init().
void pbl_soc_early_init(void) {
  // Busy waits count SYSTIMER ticks, at a fixed rate whatever the CPU clock.
  pbl_cycles_per_sec_set(arch_cycles_per_sec());

  extern void board_early_init(void);
  board_early_init();

  // After the brownout back-off, which can wait longer than the timeout.
  watchdog_init();
  watchdog_start();
}

void __attribute__((noreturn)) pbl_riscv_soc_fault(uint32_t mcause_unused) {
  (void)mcause_unused;
  prv_esp32c6_exception_handler();
}

void __attribute__((noreturn)) prv_esp32c6_exception_handler(void) {
  uint32_t mcause, mepc, mtval, mstatus, sp_val, ra_val, a0_val, a5_val;
  /* Read the argument registers first: the trap stub jumps here without
   * touching them, which is why ra below is the interrupted context's. */
  __asm volatile("mv %0, a0" : "=r"(a0_val));
  __asm volatile("mv %0, a5" : "=r"(a5_val));
  __asm volatile("csrr %0, mcause"  : "=r"(mcause));
  __asm volatile("csrr %0, mepc"    : "=r"(mepc));
  __asm volatile("csrr %0, mtval"   : "=r"(mtval));
  __asm volatile("csrr %0, mstatus" : "=r"(mstatus));
  __asm volatile("mv %0, sp"        : "=r"(sp_val));
  __asm volatile("mv %0, ra"        : "=r"(ra_val));

  const char hex[] = "0123456789abcdef";
  volatile uint32_t *fifo = (volatile uint32_t *)0x6000F000;
  volatile uint32_t *conf = (volatile uint32_t *)0x6000F004;
#define EXCPUT(c) do { for(int _i=0;_i<100000;_i++){if(*conf&2)break;} *fifo=(c); *conf|=1; } while(0)
#define EXCPUTHEX(label, val) do { \
    const char *_m = label; while (*_m) EXCPUT(*_m++); \
    for (int _i=28;_i>=0;_i-=4) EXCPUT(hex[((val)>>_i)&0xf]); \
    EXCPUT('\n'); } while(0)
  EXCPUT('\r'); EXCPUT('\n');
  /* The faulting thread and the sp its saved context sits on. backend.sp is
   * the first member of struct pbl_thread, so the handle doubles as a pointer
   * to it -- the same trick the trap entry uses. */
  struct pbl_thread *cur = pbl_thread_current();
  uint32_t tcb_val = (uint32_t)(uintptr_t)cur;
  uint32_t tcb_sp = cur ? (uint32_t)(uintptr_t)cur->backend.sp : 0u;
  const char *task_name = cur ? pbl_thread_name(cur) : "?";
  EXCPUTHEX("*** EXC mcause=", mcause);
  EXCPUTHEX("    mepc=",   mepc);
  EXCPUTHEX("    mtval=",  mtval);
  EXCPUTHEX("    mstat=",  mstatus);
  EXCPUTHEX("    sp=",     sp_val);
  EXCPUTHEX("    ra=",     ra_val);
  EXCPUTHEX("    pxCurTCB=", tcb_val);
  EXCPUTHEX("    tcb_sp=",   tcb_sp);
  EXCPUTHEX("    a0=", a0_val);
  EXCPUTHEX("    a5=", a5_val);
  if (a0_val >= 0x3fc80000u && a0_val < 0x3fce0000u) {
    volatile uint32_t *e = (volatile uint32_t *)a0_val;
    EXCPUTHEX("    a0[0]=", e[0]);
    EXCPUTHEX("    a0[1]=", e[1]);
    EXCPUTHEX("    a0[4]=", e[4]);
    EXCPUTHEX("    a0[5]=", e[5]);
    EXCPUTHEX("    a0[6]=", e[6]);
    EXCPUTHEX("    a0[7]=", e[7]);
  }
  /* Print task name */
  { const char *_m = "    task="; while (*_m) EXCPUT(*_m++);
    for (int _i=0; _i<16 && task_name[_i]; _i++) EXCPUT((unsigned char)task_name[_i]);
    EXCPUT('\n'); }
  /* Dump frame slots 0, 1, 31 and the raw bytes at tcb_sp+[0,4,124] */
  {
    volatile uint32_t *tstk = (volatile uint32_t *)tcb_sp;
    /* Use separate variables to avoid _i collision with EXCPUTHEX macro */
    uint32_t s0  = tstk[0];
    uint32_t s1  = tstk[1];
    uint32_t s31 = tstk[31];
    uint32_t s30 = tstk[30];
    uint32_t s9  = tstk[9];
    EXCPUTHEX("    fr[0]= ",  s0);
    EXCPUTHEX("    fr[1]= ",  s1);
    EXCPUTHEX("    fr[9]= ",  s9);
    EXCPUTHEX("    fr[30]=",  s30);
    EXCPUTHEX("    fr[31]=",  s31);
  }
  while (1) {}
}

/* ── Early UART output (before dbgserial) ────────────────────────── */

static void prv_early_puts(const char *s) {
  while (*s) {
    /* Wait with timeout — don't hang if no USB host connected */
    for (int i = 0; i < 50000; i++) {
      if (USB_SERIAL_JTAG_EP1_CONF & USB_SERIAL_JTAG_DATA_FREE) break;
    }
    /* Fill EP1 FIFO (max 64 bytes per packet) */
    int n = 0;
    while (*s && n < 64) {
      USB_SERIAL_JTAG_EP1 = *s++;
      n++;
    }
    /* Flush to host */
    USB_SERIAL_JTAG_EP1_CONF |= USB_SERIAL_JTAG_WR_DONE;
  }
}

/* ── Reset reason ────────────────────────────────────────────────── */

/* LP_CLKRST_RESET_CAUSE bits [4:0]. The register survives every reset except a
 * full power cycle, so a battery-side failure can be read back over USB on the
 * next boot.
 *
 * Codes checked against esp-hal's SocResetReason for esp32c6
 * (esp-hal/src/rtc_cntl/rtc/esp32c6.rs). Unlike the peripheral interrupt
 * sources, these mostly do carry over from the C3 -- but not entirely: this
 * part adds 0x06 (SDIO core) and 0x18 (JTAG resets CPU), and has nothing at
 * 0x13 or 0x17, where the C3 reports a clock glitch and a power glitch. Those
 * two are dropped rather than left in, so an unknown code reads as "unknown"
 * instead of as a glitch that this silicon cannot report.
 *
 * Latched at startup and reported from main(), because early output is lost
 * while the USB Serial/JTAG controller re-enumerates after a reset. */
uint32_t g_esp32c6_reset_cause;

const char *esp32c6_reset_reason_name(void) {
  uint32_t cause = g_esp32c6_reset_cause;
  const char *name;

  switch (cause) {
    case 0x01: name = "power-on/brownout/super-wdt"; break;
    case 0x03: name = "sw core"; break;
    case 0x05: name = "deep sleep"; break;
    case 0x06: name = "SDIO core"; break;
    case 0x07: name = "TIMG0 wdt"; break;
    case 0x08: name = "TIMG1 wdt"; break;
    case 0x09: name = "RTC wdt (core)"; break;
    case 0x0B: name = "TIMG0 wdt (cpu)"; break;
    case 0x0C: name = "sw cpu"; break;
    case 0x0D: name = "RTC wdt (cpu)"; break;
    case 0x0F: name = "BROWNOUT"; break;
    case 0x10: name = "RTC wdt (sys)"; break;
    case 0x11: name = "TIMG1 wdt (cpu)"; break;
    case 0x12: name = "super wdt"; break;
    case 0x14: name = "efuse CRC"; break;
    case 0x15: name = "USB UART"; break;
    case 0x16: name = "USB JTAG"; break;
    case 0x18: name = "JTAG cpu"; break;
    default:   name = "unknown"; break;
  }

  return name;
}

/* ── Watchdog disabling ──────────────────────────────────────────── */

/* Also called after esp_hal::init(), whose Swd::disable() only turns auto feed
 * on: it writes the whole register, clearing SWD_DISABLE, and leaves the super
 * watchdog live behind a feed that a long interrupt-off stretch defeats. */
void esp32_super_wdt_disable(void) {
  LP_WDT_SWD_WPROTECT = LP_WDT_SWD_WPROTECT_KEY;
  LP_WDT_SWD_CONF |= LP_WDT_SWD_DISABLE | LP_WDT_SWD_AUTO_FEED_EN;
  LP_WDT_SWD_WPROTECT = 0;
}

static void prv_disable_watchdogs(void) {
  /* TIMG0 WDT: unlock with magic key, then clear enable bit */
  TIMG0_WDTWPROTECT_REG = 0x50D83AA1;
  TIMG0_WDTCONFIG0_REG = 0;
  TIMG0_WDTWPROTECT_REG = 0;

  /* TIMG1 WDT: its clock is off out of reset (PCR_TIMERGROUP1_CONF clk_en
   * clear), so its WDT cannot be running. Don't touch its registers before
   * enabling that clock -- it is a bus error, not a no-op. */

  /* RTC WDT: in LP_WDT on this part, not RTC_CNTL. */
  LP_WDT_WDTWPROTECT = LP_WDT_WPROTECT_KEY;
  LP_WDT_WDTCONFIG0 = 0;
  LP_WDT_WDTWPROTECT = 0;

  /* Super WDT: unlock with magic key, then disable and let it feed itself.
   *
   * SWD_DISABLE is bit 30 here as on the C3, but SWD_AUTO_FEED_EN is bit 18,
   * not 31 -- checked against the PAC's lp_wdt/swd_conf. The C3 learned this
   * the expensive way with a different bit: aiming at the wrong one leaves the
   * super watchdog live, and it resets the chip whenever anything holds
   * interrupts off long enough (a flash erase, say). That reset takes the USB
   * PHY with it, so the board vanishes off the bus rather than rebooting
   * visibly. */
  esp32_super_wdt_disable();
}

/* ── Restart ─────────────────────────────────────────────────────── */

/* Stage hold registers follow WDTCONFIG0, one per stage. In LP_WDT here. */
#define LP_WDT_WDTCONFIG1      ESP32C6_REG32(ESP32C6_LP_WDT_BASE + 0x0004)
#define LP_WDT_WDTCONFIG2      ESP32C6_REG32(ESP32C6_LP_WDT_BASE + 0x0008)

/* WDTCONFIG0 fields. */
#define WDT_EN                  (1u << 31)
#define WDT_STG0_SHIFT          28
#define WDT_STG1_SHIFT          25
#define WDT_CPU_RESET_LEN_SHIFT 16
#define WDT_SYS_RESET_LEN_SHIFT 13
#define WDT_PAUSE_IN_SLP        (1u << 9)

/* Stage actions: 3 resets the digital system, 4 resets the power management
 * unit and the low-power peripherals as well, which is as close to a power
 * cycle as software gets on this part. */
#define WDT_ACTION_RESET_CORE   3u
#define WDT_ACTION_RESET_SYSTEM 4u

/*
 * Stage holds count the slow clock. On this part RC_SLOW is 136 kHz, per
 * esp-hal's esp-metadata/devices/esp32c6/clocks.toml, and the value is used as
 * written -- IDF's esp_restart_noos() computes
 * `ms * rtc_clk_slow_freq_get_hz() / 1000` with no halving. The C3's divide by
 * two is not repeated here.
 */
#define WDT_HOLD_MS(ms) ((ms) * (136000u / 1000u))

#define WDT_STAGE_MS 3000u

/* Keeps the watchdog live across the reboot it causes, so a chip that comes
 * back up unable to boot from flash is caught too. IDF sets this in the same
 * place for the same reason. */
#define WDT_FLASHBOOT_MOD_EN    (1u << 12)

/*
 * The ROM's own resets. IDF's esp_restart_noos() ends with
 * esp_rom_software_reset_cpu(), which is software_reset_cpu here; the whole-
 * system one next to it is the closer analogue of the C3's SW_SYS_RST and is
 * what this uses. Addresses from
 * /opt/esp-idf/components/esp_rom/esp32c6/ld/esp32c6.rom.ld.
 */
typedef void (*RomSoftwareReset)(void);
#define ROM_SOFTWARE_RESET      ((RomSoftwareReset)0x40000090)

/*
 * Arm the watchdog as a backstop for a restart that does not complete.
 *
 * Everything a reset has to walk through first -- tearing Bluetooth down,
 * taking mutexes, waiting on queues -- can block forever when the reset is the
 * consequence of the system already being broken, and the reset itself can
 * leave the chip somewhere the ROM cannot boot from. Neither has a way out on
 * this board except pulling power. With this armed, stage 0 restarts the
 * digital system and stage 1 escalates, so the watch always comes back.
 *
 * prv_disable_watchdogs() clears it at the top of the next boot.
 */
void esp32c6_arm_restart_watchdog(void) {
  LP_WDT_WDTWPROTECT = LP_WDT_WPROTECT_KEY;
  /* Clear enable first: that also resets the stage counters, so the timeout is
   * measured from here even if the watchdog was already armed. */
  LP_WDT_WDTCONFIG0 = 0;
  LP_WDT_WDTCONFIG1 = WDT_HOLD_MS(WDT_STAGE_MS);
  LP_WDT_WDTCONFIG2 = WDT_HOLD_MS(WDT_STAGE_MS);
  LP_WDT_WDTCONFIG0 = WDT_EN | WDT_PAUSE_IN_SLP | WDT_FLASHBOOT_MOD_EN |
                      (WDT_ACTION_RESET_CORE << WDT_STG0_SHIFT) |
                      (WDT_ACTION_RESET_SYSTEM << WDT_STG1_SHIFT) |
                      (7u << WDT_CPU_RESET_LEN_SHIFT) |
                      (7u << WDT_SYS_RESET_LEN_SHIFT);
  LP_WDT_WDTWPROTECT = 0;
}

/*
 * Restart the chip.
 *
 * The C3 does this by setting SW_SYS_RST in RTC_CNTL_OPTIONS0, after powering
 * the modem domain down through RTC_CNTL_DIG_PWC / DIG_ISO and holding it in
 * reset through SYSCON_WIFI_RST_EN. None of those registers exist on this
 * part: RTC_CNTL is replaced by PMU, and the modem domain is switched from
 * PMU and MODEM_SYSCON instead.
 *
 * IDF's esp_restart_noos() for this part arms the RTC watchdog as a backstop
 * and then calls the ROM's software reset, so that is what this does. An
 * earlier version armed the watchdog and only spun, on the theory that the
 * backstop alone would get there -- it does not. The watchdog never fired and
 * every reset request hung the watch in this function instead of rebooting it,
 * which is the same failure the C3 has a note about.
 *
 * TODO: power the modem domain down first, as IDF's
 * esp_bt_power_domain_off() does, once Bluetooth is turned on here. Until then
 * a restart leaves the radio powered.
 */
[[noreturn]] void esp32c6_restart(void) {
  /* Nothing may run between here and the reset. */
  __asm volatile("csrci mstatus, 8");

  /* Backstop first: if the reset below somehow leaves the chip somewhere the
   * ROM cannot boot from, the watchdog still brings it back. */
  esp32c6_arm_restart_watchdog();

  ROM_SOFTWARE_RESET();

  while (1) {}
}

/* ── Peripheral clock enable ─────────────────────────────────────── */

static void prv_enable_clocks(void) {
  /* One register per peripheral here, rather than one bit each in a shared
   * word: clk_en is bit 0 and rst_en bit 1 of every PCR_*_CONF. */
  PCR_UART0_CONF = (PCR_UART0_CONF | PCR_CLK_EN) & ~PCR_RST_EN;

  /* SYSTIMER: the kernel tick. */
  PCR_SYSTIMER_CONF = (PCR_SYSTIMER_CONF | PCR_CLK_EN) & ~PCR_RST_EN;

  /* The interrupt matrix needs its own clock on this part. It is not a
   * peripheral the C3 had to ungate at all -- the matrix there sits in the
   * always-on SYSTEM block -- and without this every INTMTX_SRC_MAP write
   * reads back as zero and no peripheral interrupt ever reaches the core. */
  PCR_INTMTX_CONF = (PCR_INTMTX_CONF | PCR_CLK_EN) & ~PCR_RST_EN;

  /* USB Serial/JTAG: the ROM initialises the PLL and USB PHY before jumping to
   * the direct-boot entry point. Do NOT reconfigure the PHY (CONF0) -- that
   * breaks the ROM's setup. Only ungate the peripheral, so EP1 FIFO writes
   * reach the host. */
  PCR_USB_DEVICE_CONF = (PCR_USB_DEVICE_CONF | PCR_CLK_EN) & ~PCR_RST_EN;
}

/* ── Flash speed ─────────────────────────────────────────────────── */

/*
 * Run instruction fetch and data reads from flash at 40 MHz dual-I/O rather
 * than the ROM's 20 MHz single-bit default.
 *
 * ESP-IDF does this in its second-stage bootloader. This port boots directly
 * without one, so nothing ever set it, and the CPU was fetching every cache
 * miss at 20 Mbit/s. This is the sequence IDF uses for an app that has no
 * bootloader (bootloader_flash_hardware_init for a RAM app): read mode,
 * clock, then CS timing.
 *
 * Dual-I/O is the standard 0xBB read, so unlike quad it needs no change to
 * the flash chip's status register. Both ROM entry points are in ROM, and the
 * CS timing is a register write, so nothing here executes from the flash being
 * reconfigured. That is why this must live in IRAM with interrupts off: an
 * instruction fetch from flash in the middle of the change would be read with
 * a half-updated mode.
 *
 *   0x4000017c  esp_rom_spiflash_config_readmode(mode)   mode 2 = DIO
 *   0x40000178  esp_rom_spiflash_config_clk(div, spi)    div 2 = 40 MHz
 */
#define ESP32C6_ROM_SPIFLASH_CONFIG_CLK      0x40000178u
#define ESP32C6_ROM_SPIFLASH_CONFIG_READMODE 0x4000017cu
#define ESP32C6_ROM_SPIFLASH_DIO_MODE        2
#define ESP32C6_SPI_MEM0_USER                0x60003018u
#define ESP32C6_SPI_MEM_CS_HOLD              (1u << 6)
#define ESP32C6_SPI_MEM_CS_SETUP             (1u << 7)

static __attribute__((section(".iram.text"), noinline)) void prv_flash_speedup(void) {
  typedef int (*ConfigReadmode)(int mode);
  typedef int (*ConfigClk)(uint8_t freqdiv, uint8_t spi);

  uint32_t mstatus;
  __asm volatile("csrrci %0, mstatus, 8" : "=r"(mstatus) :: "memory");

  ((ConfigReadmode)ESP32C6_ROM_SPIFLASH_CONFIG_READMODE)(ESP32C6_ROM_SPIFLASH_DIO_MODE);
  ((ConfigClk)ESP32C6_ROM_SPIFLASH_CONFIG_CLK)(2, 0);
  ((ConfigClk)ESP32C6_ROM_SPIFLASH_CONFIG_CLK)(2, 1);
  *(volatile uint32_t *)ESP32C6_SPI_MEM0_USER |=
      ESP32C6_SPI_MEM_CS_HOLD | ESP32C6_SPI_MEM_CS_SETUP;

  if (mstatus & 8u) {
    __asm volatile("csrsi mstatus, 8" ::: "memory");
  }
}

/* ── C startup ───────────────────────────────────────────────────── */

[[noreturn]] void prv_startup(void) {
  prv_disable_watchdogs();

  /* Enable TIMG1 clock, then disable its WDT.
   * TIMG1 clock is OFF by default — must enable before register access. */
  PCR_TIMERGROUP1_CONF = (PCR_TIMERGROUP1_CONF | PCR_CLK_EN) & ~PCR_RST_EN;
  TIMG1_WDTWPROTECT_REG = 0x50D83AA1;
  TIMG1_WDTCONFIG0_REG = 0;
  TIMG1_WDTWPROTECT_REG = 0;

  /* The C3 disables its brownout detector here, at RTC_CNTL + 0xD8. That
   * address is TIMG0 on this part, so the write is deliberately gone rather
   * than carried over -- it would have landed in a timer's register file.
   *
   * TODO: the C6's brownout detector lives in the PMU block
   * (ESP32C6_PMU_BASE). Disabling it matters here for the same reason it did
   * on the C3, where brownout resets turned out to be the battery driver
   * sweeping the comparator -- but the register has to come off the TRM
   * first, and no write is safer than the wrong write.
   */

  prv_enable_clocks();

  /* The access path filters let only masters in TEE mode through, and all but
   * the HP CPU boot in REE mode, so GDMA cannot read SRAM until they are off.
   * esp-hal does the same in its pre_init, which here only runs when
   * Bluetooth starts. */
  ESP32C6_REG32(0x600990C4u) = 0; /* HP_APM FUNC_CTRL */
  ESP32C6_REG32(0x600B38C4u) = 0; /* LP_APM FUNC_CTRL */
  ESP32C6_REG32(0x600998C4u) = 0; /* LP_APM0 FUNC_CTRL */

  /* The C3 records the crystal and APB frequencies in RTC_CNTL_STORE registers
   * here, for the ROM and the PHY library to read back. Those registers belong
   * to a block this part does not have; the equivalents live in LP_AON.
   *
   * Nothing reads them yet: only the PHY library does, and Bluetooth is off on
   * this board. Left out with a note rather than aimed at a guessed address --
   * the C3 learned what clobbering the stored XTAL frequency does, which is to
   * make the PHY compute nonsense PLL settings and spin forever in calibration.
   */

  prv_early_puts("\r\n[PebbleOS ESP32-C6] startup\r\n");

  /* Copy initialized data from flash (LMA) to DRAM (VMA) */
  memcpy(__data_start, __data_load_start, __data_end - __data_start);

  /* The Espressif blobs' own initialised data. It sits outside .data, so it
   * needs its own copy -- without it every .dram1 variable holds whatever the
   * last thing to touch that SRAM left behind. */
  memcpy(__dram1_start, __dram1_load_start, (size_t)__dram1_size);

  /* Same for code that must run out of SRAM rather than XIP flash. Written
   * through the data alias — the instruction bus is not byte-writable. */
  memcpy(__iram_data_start, __iram_load_start, (size_t)__iram_size);

  /* Needs the IRAM copy above, since the routine lives there. */
  prv_flash_speedup();

  /* Zero the BSS section */
  memset(__bss_start, 0, __bss_end - __bss_start);

  /* After the BSS wipe, or the latched value is zeroed straight back out. */
  /* LP_CLKRST_RESET_CAUSE, five bits wide. The C3 reads this from
   * RTC_CNTL + 0x38 with a six-bit mask; that address is TIMG0 here, so the
   * read would have returned a timer register and the reason would have been
   * nonsense rather than absent. */
  g_esp32c6_reset_cause = ESP32C6_REG32(ESP32C6_LP_CLKRST_BASE + 0x0010) & 0x1F;

  /* Set mtvec to the kernel's vector table base.
   * ESP32-C6 hardware forces vectored mode (mtvec bits[1:0]=01, read-only),
   * so writing the base address is sufficient — the CPU ORs in bit 0 itself.
   * The table is 4-byte aligned with one slot per CPU interrupt line; every
   * slot lands on the same entry point and mcause says what happened. */
  {
    uintptr_t vec = (uintptr_t)pbl_riscv_vectors;
    __asm volatile("csrw mtvec, %0" :: "r"(vec));
  }

  /* Configure PMP entry 0 to grant full RWX access to all addresses for
   * all privilege modes. This ensures user-mode code (when mret returns to
   * U-mode via MPP=0) can still fetch instructions from FLASH and access
   * DRAM. PMP NAPOT: address=all-ones → matches entire address space.
   *   pmpaddr0 = 0xFFFFFFFF (NAPOT: covers 0..2^34-1 for RV32)
   *   pmpcfg0  = 0x1F = L=0, A=NAPOT(3), X=1, W=1, R=1 */
  __asm volatile(
    "li   t0, 0x1fffffff   \n"  /* NAPOT: cover full 4GB = (2^32/4) - 1 */
    "csrw pmpaddr0, t0     \n"
    "li   t0, 0x1f         \n"  /* pmpcfg: A=NAPOT, R=1, W=1, X=1 */
    "csrw pmpcfg0, t0      \n"
    ::: "t0"
  );

  prv_early_puts("[PebbleOS ESP32-C6] entering main()\r\n");

  kernel_init(main);

  prv_early_puts("[PebbleOS ESP32-C6] main() returned!\r\n");
  while (1) {}
}

/* ── Direct boot entry point ─────────────────────────────────────── */

/*
 * ESP32-C6 Direct Boot layout at flash offset 0 (mapped to 0x42000000):
 *   [0x00] 0xaedb041d   — magic word 0
 *   [0x04] 0xaedb041d   — magic word 1
 *   [0x08] _start()     — first instruction executed by ROM
 *
 * The .direct_boot section is placed at the very start of FLASH by the
 * linker script, before .isr_vector.
 */
const uint32_t __attribute__((used, section(".direct_boot")))
    s_direct_boot_magic[2] = {
  0xaedb041d,
  0xaedb041d,
};

/*
 * _start is at flash offset 8 (0x42000008) — immediately after the two
 * magic words in the BOOT_HEADER region. The ROM jumps here on direct boot.
 * This trampoline sets SP and jumps to prv_startup in the main FLASH region.
 */
[[noreturn]] PBL_NAKED PBL_SECTION(".boot_entry") void _start(void) {
  __asm volatile(
    /* Set stack pointer to top of kernel RAM */
    "la sp, _estack          \n"
    /* Jump to C startup (in main FLASH region) */
    "call prv_startup         \n"
    /* Should never return */
    "1: j 1b                  \n"
  );
}
