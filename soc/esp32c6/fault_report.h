/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! ESP32-C6 crash forensics carried across a reboot in .noinit.
//! See soc/esp32c6/fault_report.c.

#include "system/reboot_reason.h"

#include <stdbool.h>
#include <stdint.h>

//! Fault report carried across a reboot in .noinit, so a fault is still
//! diagnosable when the USB console is not attached (i.e. on battery).
//! main() reports and clears it. `count` tracks consecutive faults, so a reboot
//! loop is distinguishable from a one-off.
typedef struct {
  uint32_t magic;
  uint32_t reason_code;
  uint32_t lr;
  uint32_t count;
} Esp32c3FaultReport;

extern Esp32c3FaultReport g_esp32c6_fault_report;

//! The same record, but never cleared.
//!
//! g_esp32c6_fault_report is consumed by main(): it is reported once and its
//! magic zeroed, which is right for the console but useless for bringup. The
//! console on this board is USB CDC and its host handle does not survive the
//! reset a fault causes, so the one copy of the reason code is routinely lost
//! before anyone can read it. This copy stays put and can be read over JTAG at
//! any time afterwards, which means a crash no longer has to be reproduced
//! inside a debugger window.
extern Esp32c3FaultReport g_esp32c6_fault_sticky;

#define ESP32C6_RESET_HISTORY_LEN 12

//! Ring of recent reset causes (RTC_CNTL_RESET_STATE_REG & 0x3F), also in
//! .noinit so it survives resets. This is the only way to see why the watch
//! restarted while running on battery, where nothing is capturing the console.
typedef struct {
  uint32_t magic;
  uint32_t count;                                //!< total resets recorded
  uint8_t cause[ESP32C6_RESET_HISTORY_LEN];      //!< newest last
} Esp32c3ResetHistory;

extern Esp32c3ResetHistory g_esp32c6_reset_history;

//! What is known about each reset in the history, at the same index: the
//! reason the firmware gave, or where the watchdog found the CPU stuck.
typedef struct {
  uint8_t cause;
  uint8_t reboot_code;  //!< RebootReasonCode, or the fault's code
  uint8_t isr_depth;    //!< From the watchdog: 0 none, 1 thread, more an ISR
  uint8_t reserved;
  uint32_t pc;
  uint32_t lr;
  uint32_t uptime_s;    //!< How long the previous boot had run, if known
  char thread[12];
  uint16_t data16;       //!< Out of memory: the request; watchdog: fed and active task masks
  uint16_t oom_free;     //!< Out of memory: free in the heap
  uint16_t oom_max_free; //!< Out of memory: largest free block
  uint16_t reserved2;
  uint32_t wdt_work; //!< Watchdog: the work item running on the stuck queue
} Esp32c6ResetDetail;

extern Esp32c6ResetDetail g_esp32c6_reset_detail[ESP32C6_RESET_HISTORY_LEN];

//! Appends `cause` to the ring. Called once per boot from main().
void esp32c6_record_reset_cause(uint32_t cause);

//! Logs the recorded reset causes, oldest first.
void esp32c6_report_reset_history(void);

//! Logs any fault carried over from the previous boot, then clears it.
void esp32c6_report_last_fault(void);

//! Logs the RebootReason recorded before the last restart, then clears it so
//! the next one can be recorded.
void esp32c6_report_reboot_reason(void);

//! How many of the last few recorded resets were brownouts. Must be read
//! before this boot's cause is recorded.
uint32_t esp32c6_recent_brownouts(void);

//! Set when this boot follows repeated brownouts, so the rest of the system
//! can keep the load down until the supply has recovered.

//! Records the fault and dumps it straight to the USB-Serial-JTAG FIFO.
//! Called from trigger_fault() before the system goes down.
void riscv_soc_fault_record(RebootReasonCode reason_code, uint32_t lr);

//! Stalls early boot when recent boots have browned out, so the supply can
//! recover before the display draws. Sets g_esp32c6_brownout_backoff.
void esp32c6_brownout_backoff_wait(void);

//! Records this boot's reset cause and logs the carried-over fault, the reset
//! history and the previous reboot reason.
void esp32c6_report_boot_diagnostics(void);
