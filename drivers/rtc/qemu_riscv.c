/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/* RISC-V QEMU virt RTC driver — uses mtime CLINT register */

#include <pbl/drivers/rtc.h>
#include <string.h>
#include <time.h>

/* CLINT mtime register on QEMU virt */
#define MTIME_LO  (*(volatile uint32_t *)0x0200BFF8)
#define MTIME_HI  (*(volatile uint32_t *)0x0200BFFC)
#define MTIME_HZ  10000000UL  /* 10 MHz */

static time_t s_base_time = 1720000000; /* ~July 2024 */
static uint64_t s_base_ticks = 0;

static uint64_t prv_read_mtime(void) {
  uint32_t hi, lo, hi2;
  do {
    hi = MTIME_HI;
    lo = MTIME_LO;
    hi2 = MTIME_HI;
  } while (hi != hi2);
  return ((uint64_t)hi << 32) | lo;
}

void rtc_init(void) {
  s_base_ticks = prv_read_mtime();
}

void rtc_init_timers(void) {}
void rtc_alarm_init(void) {}

time_t rtc_get_time(void) {
  uint64_t elapsed = prv_read_mtime() - s_base_ticks;
  return s_base_time + (time_t)(elapsed / MTIME_HZ);
}

void rtc_get_time_ms(time_t *out_seconds, uint16_t *out_ms) {
  uint64_t elapsed = prv_read_mtime() - s_base_ticks;
  uint64_t total_ms = (elapsed * 1000) / MTIME_HZ;
  *out_seconds = s_base_time + (time_t)(total_ms / 1000);
  *out_ms = (uint16_t)(total_ms % 1000);
}

void rtc_get_time_tm(struct pbl_tm *time_tm) {
  time_t t = rtc_get_time();
  pbl_localtime_r(&t, time_tm);
}

RtcTicks rtc_get_ticks(void) {
  uint64_t elapsed = prv_read_mtime() - s_base_ticks;
  return (RtcTicks)((elapsed * RTC_TICKS_HZ) / MTIME_HZ);
}

void rtc_set_time(time_t t) {
  s_base_time = t;
  s_base_ticks = prv_read_mtime();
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

void RTC_WriteBackupRegister(uint32_t reg, uint32_t val) {
  (void)reg; (void)val;
}

uint32_t RTC_ReadBackupRegister(uint32_t reg) {
  (void)reg;
  return 0;
}

/* Additional stubs required by PebbleOS services */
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
