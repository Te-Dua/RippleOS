/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Retained registers for the ESP32-C3 and ESP32-C6, which have no backup
 * domain the firmware uses: a block of .noinit RAM, valid across a reset while
 * its magic holds. The wall clock (CONFIG_RTC_RETAINED), the boot bits and the
 * timezone keep their state here.
 */

#include <stdint.h>
#include <string.h>

#include <pbl/kernel/compiler.h>

#define RTC_BACKUP_MAGIC 0x0BAC10E5U
#define RTC_BACKUP_COUNT 32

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

// The retained register interface the wall clock and the timezone use
void retained_write(uint8_t id, uint32_t value) {
  RTC_WriteBackupRegister(id, value);
}

uint32_t retained_read(uint8_t id) {
  return RTC_ReadBackupRegister(id);
}
