/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * RISC-V compatibility shim for ARM CMSIS intrinsics.
 *
 * Maps ARM-specific intrinsics and register definitions to RISC-V
 * equivalents or stubs for the PebbleOS RISC-V QEMU port.
 */

#pragma once

#include <stdint.h>

/* ---- Memory barrier intrinsics ---- */
#define __DSB()  __asm volatile("fence" ::: "memory")
#define __ISB()  __asm volatile("fence.i" ::: "memory")
#define __DMB()  __asm volatile("fence" ::: "memory")

/* ---- Wait for interrupt ---- */
#define __WFI()  __asm volatile("wfi")
#define __WFE()  __asm volatile("wfi")  /* No WFE on RISC-V, use WFI */

/* ---- Interrupt enable/disable ---- */
static inline void __disable_irq(void) {
  __asm volatile("csrc mstatus, 8");  /* Clear MIE bit */
}

static inline void __enable_irq(void) {
  __asm volatile("csrs mstatus, 8");  /* Set MIE bit */
}

/* ---- BASEPRI (ARM priority masking, no direct RISC-V equivalent) ---- */
static inline void __set_BASEPRI(uint32_t value) {
  (void)value;
  /* RISC-V has no BASEPRI — interrupt priority is handled differently.
   * For QEMU port we stub this out. */
}

static inline uint32_t __get_BASEPRI(void) {
  return 0;
}

/* ---- NVIC Priority Bits ---- */
#define __NVIC_PRIO_BITS  4

/* ---- SCB (System Control Block) stub ---- */
/* On ARM, SCB is a memory-mapped struct at 0xE000ED00.
 * On RISC-V there is no SCB. We create a stub struct to satisfy
 * compilation. Actual functionality must be implemented differently. */
typedef struct {
  volatile uint32_t CPUID;
  volatile uint32_t ICSR;
  volatile uint32_t VTOR;
  volatile uint32_t AIRCR;
  volatile uint32_t SCR;
  volatile uint32_t CCR;
  volatile uint32_t SHCSR;
  volatile uint32_t CFSR;
  volatile uint32_t HFSR;
  volatile uint32_t DFSR;
  volatile uint32_t MMFAR;
  volatile uint32_t BFAR;
  volatile uint32_t AFSR;
} SCB_Type_Stub;

/* Static instance — writes go nowhere useful but compilation succeeds */
extern SCB_Type_Stub _riscv_scb_stub;
#define SCB (&_riscv_scb_stub)

/* SCB bitmask defines used by PebbleOS */
#define SCB_SHCSR_MEMFAULTENA_Msk  (1UL << 16)
#define SCB_SHCSR_BUSFAULTENA_Msk  (1UL << 17)
#define SCB_SHCSR_USGFAULTENA_Msk  (1UL << 18)
#define SCB_CCR_DIV_0_TRP_Msk     (1UL << 4)
#define SCB_CFSR_STKOF_Msk        (1UL << 12)
#define SCB_ICSR_NMIPENDSET_Msk   (1UL << 31)
#define SCB_HFSR_FORCED_Msk      (1UL << 30)

/* ---- NVIC stubs ---- */
/* On RISC-V QEMU virt machine, interrupts use PLIC (Platform-Level
 * Interrupt Controller). For now, stub out NVIC calls. */

typedef int IRQn_Type;

static inline void NVIC_SetPriority(IRQn_Type IRQn, uint32_t priority) {
  (void)IRQn;
  (void)priority;
}

static inline void NVIC_EnableIRQ(IRQn_Type IRQn) {
  (void)IRQn;
}

static inline void NVIC_DisableIRQ(IRQn_Type IRQn) {
  (void)IRQn;
}

static inline void NVIC_ClearPendingIRQ(IRQn_Type IRQn) {
  (void)IRQn;
}

static inline void NVIC_SetPendingIRQ(IRQn_Type IRQn) {
  (void)IRQn;
}

static inline uint32_t __get_PSP(void) { return 0; }
static inline uint32_t __get_PRIMASK(void) { return 0; }
static inline uint32_t __get_FAULTMASK(void) { return 0; }
static inline uint32_t __get_CONTROL(void) { return 0; }
static inline void __set_CONTROL(uint32_t control) { (void)control; }
#define CONTROL_nPRIV_Msk (1UL << 0)
static inline uint32_t __get_MSP(void) { return 0; }
static inline void __set_PSP(uint32_t val) { (void)val; }
static inline void __set_MSP(uint32_t val) { (void)val; }

/* ---- DWT (Data Watchpoint and Trace) stub ---- */
typedef struct {
  volatile uint32_t CTRL;
  volatile uint32_t CYCCNT;
} DWT_Type_Stub;

extern DWT_Type_Stub _riscv_dwt_stub;
#define DWT (&_riscv_dwt_stub)

static inline void NVIC_SetPriorityGrouping(uint32_t PriorityGroup) {
  (void)PriorityGroup;
}

#if defined(CONFIG_SOC_ESP32C3)
/* Sets RTC_CNTL_OPTIONS0.SW_SYS_RST, the same bit ESP-IDF's esp_restart_noos()
 * uses, after putting the parts of the chip that bit does not reach back into a
 * state the ROM can boot from. See src/fw/startup/startup_esp32c3.c.
 *
 * The QEMU test-finisher write below is a plain no-op on this silicon, so
 * without this every reboot path on the board -- task watchdog, pbl_panic(),
 * reset_due_to_software_failure() -- fell through to the spin and wedged the
 * watch instead of restarting it. The radio keeps the link up in hardware
 * while the CPU sits here, so a phone goes on reporting the watch as
 * connected long after it has stopped running.
 *
 * The C6 then repeated it exactly, because this dispatch names chips rather
 * than testing CONFIG_SOC_ESP32: every reset request on that board stored
 * 0x5555 to a QEMU device that does not exist on silicon and spun. Any new
 * Espressif part needs an arm here, and the names differ per chip because the
 * restart lives in each SoC's own startup file. */
extern void esp32c3_restart(void) __attribute__((noreturn));
#elif defined(CONFIG_SOC_ESP32C6)
extern void esp32c6_restart(void) __attribute__((noreturn));
#endif

static inline void NVIC_SystemReset(void) {
#if defined(CONFIG_SOC_ESP32C3)
  esp32c3_restart();
#elif defined(CONFIG_SOC_ESP32C6)
  esp32c6_restart();
#else
  /* On QEMU virt: write to test finisher device at 0x100000 */
  *((volatile uint32_t *)0x100000) = 0x5555;
#endif
  while (1) {}
}

/* ---- NVIC struct stub ---- */
typedef struct {
  volatile uint32_t ISER[8];
  volatile uint32_t ICER[8];
  volatile uint32_t ISPR[8];
  volatile uint32_t ICPR[8];
  volatile uint32_t IABR[8];
  volatile uint32_t IP[240];
} NVIC_Type_Stub;

extern NVIC_Type_Stub _riscv_nvic_stub;
#define NVIC (&_riscv_nvic_stub)

/* ---- Coredump defines ---- */
#define COREDUMP_RAM_SIZE (256 * 1024)

/* ---- MPU stubs (no MPU on RISC-V QEMU virt) ---- */
typedef struct {
  volatile uint32_t TYPE;
  volatile uint32_t CTRL;
  volatile uint32_t RNR;
  volatile uint32_t RBAR;
  volatile uint32_t RASR;
} MPU_Type_Stub;

extern MPU_Type_Stub _riscv_mpu_stub;
#define MPU (&_riscv_mpu_stub)

/* ---- IRQn enums used by QEMU board ---- */
enum {
  UART1_IRQn = 1,
  UART2_IRQn = 2,
  DISPLAY_IRQn = 3,
  TIMER0_IRQn = 4,
  GPIO_IRQn = 5,
  AUDIO_IRQn = 6,
  TOUCH_IRQn = 7,
  WATCHDOG_IRQn = 8,
  MemoryManagement_IRQn = -12,
  BusFault_IRQn = -11,
  UsageFault_IRQn = -10,
};

/* ---- CoreDebug stub ---- */
typedef struct {
  volatile uint32_t DHCSR;
  volatile uint32_t DCRSR;
  volatile uint32_t DCRDR;
  volatile uint32_t DEMCR;
} CoreDebug_Type_Stub;

extern CoreDebug_Type_Stub _riscv_coredebug_stub;
#define CoreDebug (&_riscv_coredebug_stub)
#define CoreDebug_DEMCR_TRCENA_Msk  (1UL << 24)
#define DWT_CTRL_CYCCNTENA_Msk      (1UL << 0)

/* ---- SRAM_BASE ---- */
#define SRAM_BASE  0x80000000UL

/* ---- SystemCoreClock ---- */
extern uint32_t SystemCoreClock;

/* ---- Cache ---- */
/* Implemented in lib/os/mcu/cache_riscv.c */
