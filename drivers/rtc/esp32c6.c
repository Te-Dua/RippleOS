/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/* ESP32-C6 RTC driver
 *
 * Wall-clock time: SYSTIMER unit 0 (16 MHz, free-running from ROM boot).
 * The ROM leaves unit0 running (SYSTIMER_CONF bit 30 = unit0_work_en on this HW).
 * RtcTicks: the kernel's uptime in ticks, valid once the scheduler starts.
 */

#include "pbl/kernel/sched.h"
#include <pbl/drivers/rtc.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/compiler.h>
#include <string.h>
#include <time.h>

/* SYSTIMER. The register offsets inside the block are the C3's -- checked
 * against the PAC's systimer register block -- but the base is 0x6000a000
 * here, not 0x60023000. That address is AES on this part, so the C3's base
 * reads the crypto block and reports it as the time. */
#define SYSTIMER_BASE           0x6000A000
/* Use UNIT0 — ROM leaves unit0 running (bit 30 of SYSTIMER_CONF on this HW) */
#define SYSTIMER_UNIT0_OP       (*(volatile uint32_t *)(SYSTIMER_BASE + 0x04))
#define SYSTIMER_UNIT0_VALUE_HI (*(volatile uint32_t *)(SYSTIMER_BASE + 0x40))
#define SYSTIMER_UNIT0_VALUE_LO (*(volatile uint32_t *)(SYSTIMER_BASE + 0x44))

#define SYSTIMER_HZ  16000000UL  /* 16 MHz */

/* Wall-clock base */
static time_t s_base_time = 1720000000; /* ~July 2024 default */
static uint64_t s_base_systimer = 0;    /* SYSTIMER value at rtc_init/rtc_set_time */

static uint64_t prv_read_systimer(void) {
  /* Snapshot UNIT0 (ROM-started, always running at 16MHz) */
  SYSTIMER_UNIT0_OP = (1u << 30);  /* trigger snapshot */
  /* bit 29 = VALUE_VALID; sets within a few cycles */
  for (int _i = 0; _i < 1000 && !(SYSTIMER_UNIT0_OP & (1u << 29)); _i++) {}
  return ((uint64_t)SYSTIMER_UNIT0_VALUE_HI << 32) | SYSTIMER_UNIT0_VALUE_LO;
}

void rtc_init(void) {
  s_base_systimer = prv_read_systimer();
}

void rtc_init_timers(void) {}
void rtc_alarm_init(void) {}

time_t rtc_get_time(void) {
  uint64_t elapsed = prv_read_systimer() - s_base_systimer;
  return s_base_time + (time_t)(elapsed / SYSTIMER_HZ);
}

void rtc_get_time_ms(time_t *out_seconds, uint16_t *out_ms) {
  uint64_t elapsed = prv_read_systimer() - s_base_systimer;
  uint64_t total_ms = (elapsed * 1000) / SYSTIMER_HZ;
  *out_seconds = s_base_time + (time_t)(total_ms / 1000);
  *out_ms = (uint16_t)(total_ms % 1000);
}

void rtc_get_time_tm(struct pbl_tm *time_tm) {
  time_t t = rtc_get_time();
  pbl_localtime_r(&t, time_tm);
}

/* RtcTicks: use FreeRTOS tick count — valid as soon as the scheduler
 * starts, no dependency on SYSTIMER reset ordering. */
RtcTicks rtc_get_ticks(void) {
  return (RtcTicks)pbl_uptime_ticks();
}

void rtc_set_time(time_t t) {
  s_base_systimer = prv_read_systimer();
  s_base_time = t;
}

bool rtc_is_timezone_set(void) { return true; }
void rtc_set_timezone(TimezoneInfo *tz) { (void)tz; }
uint16_t rtc_get_timezone_id(void) { return 0; }
void rtc_timezone_clear(void) {}
void rtc_calibrate_frequency(uint32_t freq) { (void)freq; }

bool rtc_sanitize_struct_tm(struct pbl_tm *t) {
  (void)t;
  return false;
}

/* Backup registers, in RAM.
 *
 * The obvious home is RTC_CNTL_STORE0..3, but those offsets are shared with the
 * registers the ROM and the PHY library keep the crystal and APB frequencies
 * in, and getting one wrong there costs a boot that never completes. .noinit
 * survives every reset short of a power cycle, which -- now that a wedged
 * restart recovers by itself -- is the same set of resets these have to
 * survive. It is what carries the reboot reason to the next boot; without it
 * reboot_reason_set() wrote nowhere and a restart left no record of its cause.
 *
 * The contents are undefined after a power cycle, so a magic word gates them.
 */
#define RTC_BACKUP_MAGIC 0x0BAC10E5U
#define RTC_BACKUP_COUNT 16

static struct {
  uint32_t magic;
  uint32_t reg[RTC_BACKUP_COUNT];
} s_backup PBL_SECTION(".noinit");

static void prv_backup_init(void) {
  if (s_backup.magic != RTC_BACKUP_MAGIC) {
    memset(&s_backup, 0, sizeof(s_backup));
    s_backup.magic = RTC_BACKUP_MAGIC;
  }
}

void RTC_WriteBackupRegister(uint32_t reg, uint32_t val) {
  prv_backup_init();
  if (reg < RTC_BACKUP_COUNT) {
    s_backup.reg[reg] = val;
  }
}

uint32_t RTC_ReadBackupRegister(uint32_t reg) {
  prv_backup_init();
  return (reg < RTC_BACKUP_COUNT) ? s_backup.reg[reg] : 0;
}

#include <pbl/services/time.h>

void rtc_get_timezone(TimezoneInfo *tz) {
  memset(tz, 0, sizeof(*tz));
}

const char *rtc_get_time_string(char *buffer) {
  time_t t = rtc_get_time();
  struct pbl_tm tm;
  pbl_localtime_r(&t, &tm);
  pbl_strftime_r(buffer, 32, "%H:%M:%S", &tm);
  return buffer;
}

const char *time_t_to_string(char *buffer, time_t t) {
  struct pbl_tm tm;
  pbl_localtime_r(&t, &tm);
  pbl_strftime_r(buffer, 32, "%Y-%m-%d %H:%M:%S", &tm);
  return buffer;
}
