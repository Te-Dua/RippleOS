/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C3 startup code for PebbleOS (Direct Boot mode)
 *
 * The ESP32-C3 ROM maps 4MB of SPI flash to 0x42000000 and jumps to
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
#include <pbl/kernel/time.h>
#include <pbl/util/math.h>
#include <pbl_arch_cycle.h>
#include <string.h>

#include <pbl/kernel/compiler.h>

/* SYSTIMER clock is 16MHz; FreeRTOS tick is 1kHz → period = 16000 ticks */

/*
 * SYSTIMER_CONF bit assignments (from ESP-IDF systimer_reg.h v5):
 *   bit 31 = clk_en
 *   bit 30 = timer_unit0_work_en  (ROM sets this — UNIT0 runs from boot)
 *   bit 29 = timer_unit1_work_en
 *   bit 24 = target0_work_en  (enable TARGET0 comparator)
 *   bit 23 = target1_work_en
 *   bit 22 = target2_work_en
 */

/* ── ESP32-C3 register addresses ─────────────────────────────────── */

/* Timer Group 0 watchdog — TIMG0 base 0x6001F000 */
#define TIMG0_BASE             0x6001F000
#define TIMG0_WDTWPROTECT_REG  (*(volatile uint32_t *)(TIMG0_BASE + 0x0064))
#define TIMG0_WDTCONFIG0_REG   (*(volatile uint32_t *)(TIMG0_BASE + 0x0048))

/* Timer Group 1 watchdog — TIMG1 base 0x60020000 */
#define TIMG1_BASE             0x60020000
#define TIMG1_WDTWPROTECT_REG  (*(volatile uint32_t *)(TIMG1_BASE + 0x0064))
#define TIMG1_WDTCONFIG0_REG   (*(volatile uint32_t *)(TIMG1_BASE + 0x0048))

/* RTC_CNTL — base 0x60008000 */
#define RTC_CNTL_BASE          0x60008000
/* Offsets per ESP-IDF soc/esp32c3/rtc_cntl_reg.h. These were previously all
 * 8 bytes too high, which left the RTC watchdog registers untouched and, worse,
 * aimed the "SWD write-protect" writes at RTC_CNTL_STORE4 -- the register that
 * holds the XTAL frequency. Clobbering it makes the PHY library compute
 * nonsense PLL settings and spin forever in calibration. */
#define RTC_CNTL_WDTCONFIG0    (*(volatile uint32_t *)(RTC_CNTL_BASE + 0x0090))
#define RTC_CNTL_WDTWPROTECT   (*(volatile uint32_t *)(RTC_CNTL_BASE + 0x00A8))
#define RTC_CNTL_SWD_CONF      (*(volatile uint32_t *)(RTC_CNTL_BASE + 0x00AC))
#define RTC_CNTL_SWD_WPROTECT  (*(volatile uint32_t *)(RTC_CNTL_BASE + 0x00B0))

/* Clock frequencies the ROM and the PHY library read back. Stored as the value
 * duplicated into both 16-bit halves. */
#define RTC_XTAL_FREQ_REG      (*(volatile uint32_t *)(RTC_CNTL_BASE + 0x00B8))
#define RTC_APB_FREQ_REG       (*(volatile uint32_t *)(RTC_CNTL_BASE + 0x00BC))
#define RTC_FREQ_ENCODE(v)     (((v) & 0xFFFF) | (((v) & 0xFFFF) << 16))

/* SYSTEM (clock/reset control) — base 0x600C0000 */
#define SYSTEM_BASE            0x600C0000
#define SYSTEM_PERIP_CLK_EN0   (*(volatile uint32_t *)(SYSTEM_BASE + 0x0010))
#define SYSTEM_PERIP_RST_EN0   (*(volatile uint32_t *)(SYSTEM_BASE + 0x0018))

/* Clock enable bits in SYSTEM_PERIP_CLK_EN0 */
#define SYSTEM_UART_CLK_EN        (1 << 2)
#define SYSTEM_SYSTIMER_CLK_EN    (1 << 22)
#define SYSTEM_USB_DEVICE_CLK_EN  (1 << 24)

/* Reset bits in SYSTEM_PERIP_RST_EN0 */
#define SYSTEM_UART_RST           (1 << 2)
#define SYSTEM_SYSTIMER_RST       (1 << 22)
#define SYSTEM_USB_DEVICE_RST     (1 << 24)

/* USB Serial/JTAG controller — used for debug output over USB */
#define USB_SERIAL_JTAG_BASE     0x60043000
#define USB_SERIAL_JTAG_EP1      (*(volatile uint32_t *)(USB_SERIAL_JTAG_BASE + 0x00))
#define USB_SERIAL_JTAG_EP1_CONF (*(volatile uint32_t *)(USB_SERIAL_JTAG_BASE + 0x04))
#define USB_SERIAL_JTAG_CONF0    (*(volatile uint32_t *)(USB_SERIAL_JTAG_BASE + 0x18))
#define USB_SERIAL_JTAG_WR_DONE    (1 << 0)
#define USB_SERIAL_JTAG_DATA_FREE  (1 << 1)
/* CONF0 bits for USB PHY initialization */
#define USB_SERIAL_JTAG_DP_PULLUP      (1 << 7)
#define USB_SERIAL_JTAG_USB_PAD_ENABLE (1 << 13)

/* ── BBPLL (480MHz PLL) initialization ───────────────────────────── */

/* RTC_CNTL_OPTIONS0 — PLL power control */
#define RTC_CNTL_OPTIONS0      (*(volatile uint32_t *)(RTC_CNTL_BASE + 0x0000))
#define BBPLL_FORCE_PD_BITS    ((1 << 6) | (1 << 8) | (1 << 10))

/* Analog config registers for internal I2C bus */
#define I2C_MST_ANA_CONF0      (*(volatile uint32_t *)0x6000E040)
#define ANA_CONFIG             (*(volatile uint32_t *)0x6000E044)

/* ROM I2C functions at fixed addresses (from ESP32-C3 ROM) */
typedef void (*rom_i2c_write_t)(uint8_t block, uint8_t host, uint8_t reg,
                                uint8_t data);
typedef void (*rom_i2c_writemask_t)(uint8_t block, uint8_t host, uint8_t reg,
                                   uint8_t msb, uint8_t lsb, uint8_t data);
#define rom_i2c_writeReg      ((rom_i2c_write_t)0x4000195c)
#define rom_i2c_writeReg_Mask ((rom_i2c_writemask_t)0x40001960)

#define I2C_BBPLL      0x66
#define I2C_BBPLL_HOST 0

static void __attribute__((unused)) prv_enable_bbpll(void) {
  /* Power up BBPLL: clear force-power-down bits */
  RTC_CNTL_OPTIONS0 &= ~BBPLL_FORCE_PD_BITS;

  /* Enable I2C bus for BBPLL configuration */
  ANA_CONFIG &= ~(1 << 17);  /* Clear ANA_I2C_BBPLL_M */

  /* Configure BBPLL for 480MHz from 40MHz XTAL via ROM I2C functions.
   * Parameters from ESP-IDF: div_ref=0, div7_0=8, dchgp=5, dcur=3. */
  rom_i2c_writeReg(I2C_BBPLL, I2C_BBPLL_HOST, 2,
                   (5 << 4) | 0);           /* reg2: dchgp=5, div_ref=0 */
  rom_i2c_writeReg(I2C_BBPLL, I2C_BBPLL_HOST, 3, 8); /* reg3: div7_0=8 */
  rom_i2c_writeReg_Mask(I2C_BBPLL, I2C_BBPLL_HOST,
                        5, 2, 0, 0);        /* reg5[2:0]: dr1=0 */
  rom_i2c_writeReg_Mask(I2C_BBPLL, I2C_BBPLL_HOST,
                        5, 6, 4, 0);        /* reg5[6:4]: dr3=0 */
  rom_i2c_writeReg(I2C_BBPLL, I2C_BBPLL_HOST, 6,
                   (1 << 6) | 3);           /* reg6: dlref_sel=1, dcur=3 */
  rom_i2c_writeReg_Mask(I2C_BBPLL, I2C_BBPLL_HOST,
                        4, 1, 1, 1);        /* reg4[1]: mode_hf=1 (480MHz) */

  /* Start BBPLL calibration */
  I2C_MST_ANA_CONF0 &= ~(1 << 2);  /* Clear BBPLL_STOP_FORCE_HIGH */
  I2C_MST_ANA_CONF0 |= (1 << 3);   /* Set BBPLL_STOP_FORCE_LOW */

  /* Wait for PLL to lock */
  for (volatile int i = 0; i < 5000; i++) {}
}

/* ── ESP32-C3 SYSTIMER register definitions ──────────────────────── */

/* SYSTIMER registers — offsets from ESP-IDF soc/esp32c3/include/soc/systimer_reg.h v5.2.5 */
#define SYSTIMER_BASE_ADDR      0x60023000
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
#define SYSTIMER_UNIT1_VAL_HI   (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x38))
#define SYSTIMER_UNIT1_VAL_LO   (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x3C))
#define SYSTIMER_COMP0_LOAD_REG (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x50))
#define SYSTIMER_INT_ENA_REG    (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x64))
#define SYSTIMER_INT_RAW_REG    (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x68))
#define SYSTIMER_INT_CLR_REG    (*(volatile uint32_t *)(SYSTIMER_BASE_ADDR + 0x6C))

/* Interrupt matrix registers */
#define INTMTX_BASE_ADDR             0x600C2000
/* SYSTIMER_TARGET0_EDGE_INT is peripheral source 37; map reg at base+37*4=base+0x94 */
#define SYSTIMER_TARGET0_INT_MAP_REG (*(volatile uint32_t *)(INTMTX_BASE_ADDR + 0x094))
#define CPU_INT_ENABLE_REG           (*(volatile uint32_t *)(INTMTX_BASE_ADDR + 0x104))
#define CPU_INT_TYPE_REG             (*(volatile uint32_t *)(INTMTX_BASE_ADDR + 0x108))
#define CPU_INT_CLEAR_REG            (*(volatile uint32_t *)(INTMTX_BASE_ADDR + 0x10C))
#define CPU_INT_THRESH_REG           (*(volatile uint32_t *)(INTMTX_BASE_ADDR + 0x194))
#define CPU_INT_PRI_REG(n)           (*(volatile uint32_t *)(INTMTX_BASE_ADDR + 0x114 + (n)*4))
#define SYSTIMER_CPU_INT_LINE        7

static void prv_early_puts(const char *s);

/* ── System timer ────────────────────────────────────────────────
 *
 * UNIT0 is the kernel's clock source, 16 MHz and free running from ROM boot;
 * its low 32 bits wrap every 268 s and the kernel extends them. TARGET0 is the
 * clock event, an alarm compared against UNIT0 that fires once per set_next().
 */

#define SYSTIMER_HZ 16000000u

static uint64_t prv_systimer_now(void) {
  SYSTIMER_UNIT0_OP = (1u << 30);
  for (int i = 0; i < 100 && !(SYSTIMER_UNIT0_OP & (1u << 29)); i++) {
  }
  uint32_t hi = SYSTIMER_UNIT0_VAL_HI;
  uint32_t lo = SYSTIMER_UNIT0_VAL_LO;
  return ((uint64_t)hi << 32) | lo;
}

static void prv_set_target(uint64_t target) {
  SYSTIMER_TARGET0_HI_REG = (uint32_t)(target >> 32);
  SYSTIMER_TARGET0_LO_REG = (uint32_t)target;
  SYSTIMER_COMP0_LOAD_REG = 1;
}

static uint32_t prv_cs_read(const struct pbl_clocksource *cs) {
  return (uint32_t)prv_systimer_now();
}

/* Closest an alarm is set, 10 us. The comparator fires only when the counter
 * reaches the target, so a target the counter passes before the load takes
 * effect never fires: the tick stops, and nothing sleeping wakes again. */
#define SYSTIMER_ALARM_MARGIN 160u

static void prv_ce_set_next(const struct pbl_clockevent *ce, uint32_t delta) {
  uint64_t target = prv_systimer_now() + PBL_MAX(delta, SYSTIMER_ALARM_MARGIN);

  prv_set_target(target);
  /* Until the target is still ahead once loaded, or has already fired. */
  for (;;) {
    if (SYSTIMER_INT_RAW_REG & (1u << 0)) {
      break;
    }
    const uint64_t now = prv_systimer_now();
    if ((int64_t)(target - now) > 0) {
      break;
    }
    target = now + SYSTIMER_ALARM_MARGIN;
    prv_set_target(target);
  }
  SYSTIMER_INT_ENA_REG = (1u << 0);
}

static void prv_ce_shutdown(const struct pbl_clockevent *ce) {
  SYSTIMER_INT_ENA_REG = 0;
}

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

void esp32c3_systimer_isr(void) {
  /* The line's latched edge first, or an alarm that fires in between loses
   * its edge and the tick stops for good. */
  CPU_INT_CLEAR_REG = (1u << SYSTIMER_CPU_INT_LINE);
  SYSTIMER_INT_CLR_REG = (1u << 0);
  pbl_clockevent_handler(&s_systimer_ce);
}

// Both devices share the timer.
static int prv_timer_init(const struct pbl_device *dev) {
  static bool s_started;

  if (!s_started) {
    s_started = true;

    extern void esp32c3_intr_init(void);
    esp32c3_intr_init();

    /* Open the clock gate (bit 31); UNIT0 (bit 30) is already running from
     * ROM, so |= keeps it going. */
    SYSTIMER_CONF_REG |= (1u << 31);

    /* TARGET0 in alarm mode against UNIT0, its interrupt off until armed. */
    SYSTIMER_TARGET0_CONF_R = 0;
    SYSTIMER_INT_ENA_REG = 0;
    SYSTIMER_CONF_REG |= (1u << 24); /* target0_work_en */

    /* Route the edge-triggered TARGET0 source to its CPU line, priority 1. */
    SYSTIMER_TARGET0_INT_MAP_REG = SYSTIMER_CPU_INT_LINE;
    CPU_INT_TYPE_REG |= (1u << SYSTIMER_CPU_INT_LINE);
    CPU_INT_PRI_REG(SYSTIMER_CPU_INT_LINE) = 1;
    CPU_INT_THRESH_REG = 0;
    SYSTIMER_INT_CLR_REG = (1u << 0);
    CPU_INT_CLEAR_REG = (1u << SYSTIMER_CPU_INT_LINE);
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
void __attribute__((noreturn)) prv_esp32c3_exception_handler(void);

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
}

void __attribute__((noreturn)) pbl_riscv_soc_fault(uint32_t mcause_unused) {
  (void)mcause_unused;
  prv_esp32c3_exception_handler();
}

void __attribute__((noreturn)) prv_esp32c3_exception_handler(void) {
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
  volatile uint32_t *fifo = (volatile uint32_t *)0x60043000;
  volatile uint32_t *conf = (volatile uint32_t *)0x60043004;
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

/* RTC_CNTL_RESET_STATE_REG bits [5:0], codes per soc/reset_reasons.h. The
 * register survives every reset except a full power cycle, so a battery-side
 * failure can be read back over USB on the next boot.
 *
 * Latched at startup and reported from main(), because early output is lost
 * while the USB Serial/JTAG controller re-enumerates after a reset. */
uint32_t g_esp32c3_reset_cause;

const char *esp32c3_reset_reason_name(void) {
  uint32_t cause = g_esp32c3_reset_cause;
  const char *name;

  switch (cause) {
    case 0x01: name = "power-on/brownout/super-wdt"; break;
    case 0x03: name = "sw core"; break;
    case 0x05: name = "deep sleep"; break;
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
    case 0x13: name = "clock glitch"; break;
    case 0x14: name = "efuse CRC"; break;
    case 0x15: name = "USB UART"; break;
    case 0x16: name = "USB JTAG"; break;
    case 0x17: name = "POWER GLITCH"; break;
    default:   name = "unknown"; break;
  }

  return name;
}

/* ── Watchdog disabling ──────────────────────────────────────────── */

/* Also called after esp_hal::init(), whose Swd::disable() only turns auto feed
 * on: it writes the whole register, clearing SWD_DISABLE (bit 30). Auto feed is
 * bit 31 here. */
void esp32_super_wdt_disable(void) {
  RTC_CNTL_SWD_WPROTECT = 0x8F1D312A;
  RTC_CNTL_SWD_CONF |= (1u << 30) | (1u << 31);
  RTC_CNTL_SWD_WPROTECT = 0;
}

static void prv_disable_watchdogs(void) {
  /* TIMG0 WDT: unlock with magic key, then clear enable bit */
  TIMG0_WDTWPROTECT_REG = 0x50D83AA1;
  TIMG0_WDTCONFIG0_REG = 0;
  TIMG0_WDTWPROTECT_REG = 0;

  /* TIMG1 WDT: clock is OFF by default (SYSTEM_PERIP_CLK_EN0 bit 13 = 0),
   * so its WDT cannot be running. Don't access its registers without
   * enabling the clock first — that would cause a bus error. */

  /* RTC WDT: unlock with magic key, then clear enable bit */
  RTC_CNTL_WDTWPROTECT = 0x50D83AA1;
  RTC_CNTL_WDTCONFIG0 = 0;
  RTC_CNTL_WDTWPROTECT = 0;

  /* Super WDT: unlock with magic key, then disable and let it feed itself.
   *
   * SWD_DISABLE is bit 30 and SWD_AUTO_FEED_EN bit 31, per esp-pacs
   * rtc_cntl/swd_conf. This used to set bit 28, which is SWD_RST_FLAG_CLR, so
   * the super watchdog was never actually disabled: it reset the chip with
   * cause 0x12 (RESET_REASON_SYS_SUPER_WDT) whenever anything held interrupts
   * off long enough -- a flash erase, for instance. That reset takes the RTC
   * module with it, so the USB PHY goes too and the board simply vanishes off
   * the bus rather than rebooting visibly. */
  esp32_super_wdt_disable();
}

/* ── Restart ─────────────────────────────────────────────────────── */

/* Stage hold registers follow WDTCONFIG0, one per stage. */
#define RTC_CNTL_WDTCONFIG1    (*(volatile uint32_t *)(RTC_CNTL_BASE + 0x0094))
#define RTC_CNTL_WDTCONFIG2    (*(volatile uint32_t *)(RTC_CNTL_BASE + 0x0098))

/* WDTCONFIG0 fields. */
#define WDT_EN                  (1u << 31)
#define WDT_STG0_SHIFT          28
#define WDT_STG1_SHIFT          25
#define WDT_CPU_RESET_LEN_SHIFT 16
#define WDT_SYS_RESET_LEN_SHIFT 13
#define WDT_PAUSE_IN_SLP        (1u << 9)

/* Stage actions: 3 resets the digital system, the same scope as SW_SYS_RST;
 * 4 resets the power management unit and the RTC peripherals as well, which
 * is as close to a power cycle as software gets on this part. */
#define WDT_ACTION_RESET_CORE   3u
#define WDT_ACTION_RESET_SYSTEM 4u

/* The stages count RTC_SLOW_CLK ticks — the ~150 kHz RC oscillator — and the
 * hardware halves the hold value before using it. */
#define WDT_HOLD_MS(ms) ((ms) * (150000u / 1000u) / 2u)

#define WDT_STAGE_MS 3000u

/* Modem blocks held in reset while the domain powers down. Same mask
 * esp32c3_bt_ctrl.c pulses when it powers the domain up. */
#define SYSCON_WIFI_RST_EN (*(volatile uint32_t *)(0x60026000 + 0x018))
#define MODEM_RESET_MASK                                                   \
  ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 9) | \
   (1u << 11) | (1u << 13))

#define RTC_CNTL_DIG_PWC        (*(volatile uint32_t *)(RTC_CNTL_BASE + 0x0088))
#define RTC_CNTL_DIG_ISO        (*(volatile uint32_t *)(RTC_CNTL_BASE + 0x008C))
#define RTC_CNTL_BT_FORCE_PD    (1u << 11)
#define RTC_CNTL_WIFI_FORCE_PD  (1u << 17)
#define RTC_CNTL_BT_FORCE_ISO   (1u << 22)
#define RTC_CNTL_WIFI_FORCE_ISO (1u << 28)

#define SYSTEM_CPU_PER_CONF (*(volatile uint32_t *)(SYSTEM_BASE + 0x0008))
#define SYSTEM_SYSCLK_CONF  (*(volatile uint32_t *)(SYSTEM_BASE + 0x0058))

#define RTC_CNTL_SW_SYS_RST (1u << 31)

/*
 * Arm the RTC watchdog as a backstop for a restart that does not complete.
 *
 * Everything a reset has to walk through first -- tearing Bluetooth down,
 * taking mutexes, waiting on queues -- can block forever when the reset is the
 * consequence of the system already being broken, and the reset itself can
 * leave the chip somewhere the ROM cannot boot from. Neither has any way out on
 * this board except pulling power. With this armed, stage 0 restarts the
 * digital system and stage 1 escalates to the RTC domain, so the watch always
 * comes back on its own.
 *
 * prv_disable_watchdogs() clears it at the top of the next boot.
 */
void esp32c3_arm_restart_watchdog(void) {
  RTC_CNTL_WDTWPROTECT = 0x50D83AA1;
  /* Clear enable first: that also resets the stage counters, so the timeout is
   * measured from here even if the watchdog was already armed. */
  RTC_CNTL_WDTCONFIG0 = 0;
  RTC_CNTL_WDTCONFIG1 = WDT_HOLD_MS(WDT_STAGE_MS);
  RTC_CNTL_WDTCONFIG2 = WDT_HOLD_MS(WDT_STAGE_MS);
  RTC_CNTL_WDTCONFIG0 = WDT_EN | WDT_PAUSE_IN_SLP |
                        (WDT_ACTION_RESET_CORE << WDT_STG0_SHIFT) |
                        (WDT_ACTION_RESET_SYSTEM << WDT_STG1_SHIFT) |
                        (7u << WDT_CPU_RESET_LEN_SHIFT) |
                        (7u << WDT_SYS_RESET_LEN_SHIFT);
  RTC_CNTL_WDTWPROTECT = 0;
}

/*
 * Restart the chip. Mirrors what ESP-IDF's esp_restart_noos() does before it
 * sets the same bit: SW_SYS_RST resets the digital system only, so anything
 * left running in the RTC domain survives into the next boot.
 */
[[noreturn]] void esp32c3_restart(void) {
  /* Nothing may run between here and the reset — the radio's link-layer ISR
   * touches the modem domain that goes down below. */
  __asm volatile("csrci mstatus, 8");

  esp32c3_arm_restart_watchdog();

  /* The radio's power domain is switched from RTC_CNTL, which SW_SYS_RST does
   * not reach. Left alone it stays powered and un-isolated with the link layer
   * mid-transaction, and the next boot brings the PHY up on top of that.
   * Isolate then power down, as IDF's esp_bt_power_domain_off() does. */
  SYSCON_WIFI_RST_EN |= MODEM_RESET_MASK;
  RTC_CNTL_DIG_ISO |= RTC_CNTL_BT_FORCE_ISO | RTC_CNTL_WIFI_FORCE_ISO;
  RTC_CNTL_DIG_PWC |= RTC_CNTL_BT_FORCE_PD | RTC_CNTL_WIFI_FORCE_PD;

  /* Back to the clock configuration the ROM expects, and the one the stored
   * APB frequency describes. Dropping off the PLL also takes the core current
   * back down before the reset, which this board is sensitive to. */
  SYSTEM_CPU_PER_CONF &= ~0x3u;
  SYSTEM_SYSCLK_CONF &= ~(0x3u << 10);  /* SOC_CLK_SEL = XTAL */
  RTC_APB_FREQ_REG = RTC_FREQ_ENCODE(40000000 >> 12);

  RTC_CNTL_OPTIONS0 |= RTC_CNTL_SW_SYS_RST;

  while (1) {}
}

/* ── Peripheral clock enable ─────────────────────────────────────── */

static void prv_enable_clocks(void) {
  /* Enable UART0 clock and clear its reset */
  SYSTEM_PERIP_CLK_EN0 |= SYSTEM_UART_CLK_EN;
  SYSTEM_PERIP_RST_EN0 &= ~SYSTEM_UART_RST;

  /* Enable SYSTIMER clock and clear its reset (needed for FreeRTOS tick) */
  SYSTEM_PERIP_CLK_EN0 |= SYSTEM_SYSTIMER_CLK_EN;
  SYSTEM_PERIP_RST_EN0 &= ~SYSTEM_SYSTIMER_RST;

  /* USB Serial/JTAG: The ROM initializes BBPLL and USB PHY before
   * jumping to our direct-boot entry point. Do NOT reconfigure the PHY
   * (CONF0) — that breaks the ROM's USB setup. Just ensure the USB
   * peripheral clock is enabled so EP1 FIFO writes reach the host. */
  SYSTEM_PERIP_CLK_EN0 |= SYSTEM_USB_DEVICE_CLK_EN;
  SYSTEM_PERIP_RST_EN0 &= ~SYSTEM_USB_DEVICE_RST;
}

/* ── C startup ───────────────────────────────────────────────────── */

[[noreturn]] void prv_startup(void) {
  prv_disable_watchdogs();

  /* Enable TIMG1 clock, then disable its WDT.
   * TIMG1 clock is OFF by default — must enable before register access. */
  SYSTEM_PERIP_CLK_EN0 |= (1 << 13);   /* TIMERGROUP1_CLK_EN */
  SYSTEM_PERIP_RST_EN0 &= ~(1 << 13);  /* Clear TIMERGROUP1_RST */
  TIMG1_WDTWPROTECT_REG = 0x50D83AA1;
  TIMG1_WDTCONFIG0_REG = 0;
  TIMG1_WDTWPROTECT_REG = 0;

  /* Disable brownout detector */
  *(volatile uint32_t *)(0x60008000 + 0x00D8) = 0;  /* RTC_CNTL_BROWN_OUT_REG */

  prv_enable_clocks();

  /* The board runs a 40 MHz crystal; APB is 40 MHz until the PLL switch. */
  RTC_XTAL_FREQ_REG = RTC_FREQ_ENCODE(40);
  RTC_APB_FREQ_REG = RTC_FREQ_ENCODE(40000000 >> 12);

  prv_early_puts("\r\n[PebbleOS ESP32-C3] startup\r\n");

  /* Copy initialized data from flash (LMA) to DRAM (VMA) */
  memcpy(__data_start, __data_load_start, __data_end - __data_start);

  /* The Espressif blobs' own initialised data. It sits outside .data, so it
   * needs its own copy -- without it every .dram1 variable holds whatever the
   * last thing to touch that SRAM left behind. */
  memcpy(__dram1_start, __dram1_load_start, (size_t)__dram1_size);

  /* Same for code that must run out of SRAM rather than XIP flash. Written
   * through the data alias — the instruction bus is not byte-writable. */
  memcpy(__iram_data_start, __iram_load_start, (size_t)__iram_size);

  /* Zero the BSS section */
  memset(__bss_start, 0, __bss_end - __bss_start);

  /* After the BSS wipe, or the latched value is zeroed straight back out. */
  g_esp32c3_reset_cause = *(volatile uint32_t *)(0x60008000 + 0x0038) & 0x3F;

  /* Set mtvec to the kernel's vector table base.
   * ESP32-C3 hardware forces vectored mode (mtvec bits[1:0]=01, read-only),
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

  prv_early_puts("[PebbleOS ESP32-C3] entering main()\r\n");

  kernel_init(main);

  prv_early_puts("[PebbleOS ESP32-C3] main() returned!\r\n");
  while (1) {}
}

/* ── Direct boot entry point ─────────────────────────────────────── */

/*
 * ESP32-C3 Direct Boot layout at flash offset 0 (mapped to 0x42000000):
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
