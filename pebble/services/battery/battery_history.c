/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! Battery history: level and charger events, kept in flash across reboots.
//!
//! Records are appended to one of two files. NOR flash can't rewrite a record
//! in place, so when the current file fills up the older one is deleted and
//! writing continues there: the history always holds one to two files' worth.
//!
//! The wall clock restarts from a default on reboot until the phone sets it, so
//! records made before then wait in RAM and are backdated by uptime once it is.

#include <stdbool.h>

#include <pbl/drivers/rtc.h>
#include <pbl/kernel/mutex.h>
#include <pbl/logging/logging.h>
#include <pbl/services/battery/battery_history.h>
#include <pbl/services/filesystem/pfs.h>
#include <pbl/util/size.h>

#include <system/version.h>

PBL_LOG_MODULE_DECLARE(service_battery, CONFIG_SERVICE_BATTERY_LOG_LEVEL);

#define HISTORY_RECORDS_PER_FILE 256
#define HISTORY_EMPTY_SEQ        UINT32_MAX
#define HISTORY_PENDING_MAX      8
//! Records wait no longer than this for the clock; after that they keep its time
#define HISTORY_PENDING_MAX_S (10 * 60)

typedef struct __attribute__((packed)) HistoryRecord {
  uint32_t seq;
  uint32_t time;
  uint16_t millivolts;
  uint8_t percent;
  uint8_t event;
} HistoryRecord;

#define HISTORY_FILE_SIZE (HISTORY_RECORDS_PER_FILE * sizeof(HistoryRecord))

static const char *const s_file_names[] = {"battlog0", "battlog1"};

static PBL_MUTEX_DEFINE(s_lock);
static bool s_loaded;
static unsigned s_file;
static uint32_t s_slot;
static uint32_t s_next_seq;

typedef struct PendingRecord {
  RtcTicks ticks;
  uint16_t millivolts;
  uint8_t percent;
  uint8_t event;
} PendingRecord;

static PendingRecord s_pending[HISTORY_PENDING_MAX];
static uint32_t s_num_pending;

//! Count the records in a file and find the sequence number of the last one.
static uint32_t prv_scan_file(unsigned file, uint32_t *last_seq) {
  *last_seq = HISTORY_EMPTY_SEQ;
  const int fd = pfs_open(s_file_names[file], OP_FLAG_READ, FILE_TYPE_STATIC, 0);
  if (fd < 0) {
    return 0;
  }
  uint32_t count = 0;
  HistoryRecord rec;
  while (count < HISTORY_RECORDS_PER_FILE && pfs_read(fd, &rec, sizeof(rec)) == sizeof(rec) &&
         rec.seq != HISTORY_EMPTY_SEQ) {
    *last_seq = rec.seq;
    count++;
  }
  pfs_close(fd);
  return count;
}

static void prv_load(void) {
  uint32_t last_seq[ARRAY_LENGTH(s_file_names)];
  uint32_t count[ARRAY_LENGTH(s_file_names)];
  for (unsigned i = 0; i < ARRAY_LENGTH(s_file_names); i++) {
    count[i] = prv_scan_file(i, &last_seq[i]);
  }
  // The current file holds the newest record
  s_file = 0;
  if (count[1] > 0 && (count[0] == 0 || last_seq[1] > last_seq[0])) {
    s_file = 1;
  }
  s_slot = count[s_file];
  s_next_seq = (count[s_file] > 0) ? last_seq[s_file] + 1 : 0;
  s_loaded = true;
}

static void prv_write_locked(time_t time, uint8_t event, uint8_t percent, uint16_t millivolts) {
  if (!s_loaded) {
    prv_load();
  }
  if (s_slot >= HISTORY_RECORDS_PER_FILE) {
    s_file = (s_file + 1) % ARRAY_LENGTH(s_file_names);
    (void)pfs_remove(s_file_names[s_file]);
    s_slot = 0;
  }

  const HistoryRecord rec = {
    .seq = s_next_seq,
    .time = (uint32_t)time,
    .millivolts = millivolts,
    .percent = percent,
    .event = event,
  };
  const int fd = pfs_open(s_file_names[s_file], OP_FLAG_READ | OP_FLAG_WRITE, FILE_TYPE_STATIC,
                          HISTORY_FILE_SIZE);
  if (fd < 0) {
    PBL_LOG_ERR("Could not open battery history: %d", fd);
    return;
  }
  if (pfs_seek(fd, (int)(s_slot * sizeof(rec)), FSeekSet) >= 0 &&
      pfs_write(fd, &rec, sizeof(rec)) == sizeof(rec)) {
    s_slot++;
    s_next_seq++;
  } else {
    PBL_LOG_ERR("Could not write battery history");
  }
  pfs_close(fd);
}

static bool prv_clock_is_set(void) {
  return rtc_get_time() >= (time_t)TINTIN_METADATA.version_timestamp;
}

static uint32_t prv_age_s(const PendingRecord *p) {
  return (uint32_t)((rtc_get_ticks() - p->ticks) / RTC_TICKS_HZ);
}

//! Write the waiting records once the clock is set, or once they have waited
//! too long; @p force writes them regardless.
static void prv_flush_pending_locked(bool force) {
  if (s_num_pending == 0) {
    return;
  }
  if (!force && !prv_clock_is_set() && prv_age_s(&s_pending[0]) < HISTORY_PENDING_MAX_S) {
    return;
  }
  const time_t now = rtc_get_time();
  for (uint32_t i = 0; i < s_num_pending; i++) {
    const PendingRecord *p = &s_pending[i];
    prv_write_locked(now - (time_t)prv_age_s(p), p->event, p->percent, p->millivolts);
  }
  s_num_pending = 0;
}

void battery_history_record(BatteryHistoryEvent event, uint8_t percent, uint16_t millivolts) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  prv_flush_pending_locked(false);
  if (s_num_pending == 0 && prv_clock_is_set()) {
    prv_write_locked(rtc_get_time(), (uint8_t)event, percent, millivolts);
  } else {
    if (s_num_pending == HISTORY_PENDING_MAX) {
      prv_flush_pending_locked(true);
    }
    s_pending[s_num_pending++] = (PendingRecord){
      .ticks = rtc_get_ticks(),
      .millivolts = millivolts,
      .percent = percent,
      .event = (uint8_t)event,
    };
  }
  pbl_mutex_unlock(&s_lock);
}

void battery_history_poll(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  prv_flush_pending_locked(false);
  pbl_mutex_unlock(&s_lock);
}

#ifdef CONFIG_SHELL
#include <pbl/shell/shell.h>

static const char *prv_event_name(uint8_t event) {
  switch (event) {
    case BatteryHistoryEvent_Level:
      return "";
    case BatteryHistoryEvent_Boot:
      return "boot";
    case BatteryHistoryEvent_Unplugged:
      return "unplugged";
    case BatteryHistoryEvent_ChargingStarted:
      return "charging started";
    case BatteryHistoryEvent_ChargeComplete:
      return "charge complete";
    default:
      return "?";
  }
}

static void prv_print_file(const struct pbl_shell *sh, unsigned file) {
  const int fd = pfs_open(s_file_names[file], OP_FLAG_READ, FILE_TYPE_STATIC, 0);
  if (fd < 0) {
    return;
  }
  HistoryRecord rec;
  char time_buf[TIME_STRING_BUFFER_SIZE];
  for (uint32_t i = 0; i < HISTORY_RECORDS_PER_FILE; i++) {
    if (pfs_read(fd, &rec, sizeof(rec)) != sizeof(rec) || rec.seq == HISTORY_EMPTY_SEQ) {
      break;
    }
    pbl_shell_print(sh, "%s %3u%% %4u mV %s", time_t_to_string(time_buf, (time_t)rec.time),
                    rec.percent, rec.millivolts, prv_event_name(rec.event));
  }
  pfs_close(fd);
}

static int prv_cmd_log(const struct pbl_shell *sh, size_t argc, char **argv) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  prv_flush_pending_locked(false);
  if (!s_loaded) {
    prv_load();
  }
  // Oldest first: the other file, then the current one
  prv_print_file(sh, (s_file + 1) % ARRAY_LENGTH(s_file_names));
  prv_print_file(sh, s_file);
  for (uint32_t i = 0; i < s_num_pending; i++) {
    pbl_shell_print(sh, "%lus ago %3u%% %4u mV %s (clock not set yet)",
                    (unsigned long)prv_age_s(&s_pending[i]), s_pending[i].percent,
                    s_pending[i].millivolts, prv_event_name(s_pending[i].event));
  }
  pbl_mutex_unlock(&s_lock);
  return 0;
}

static int prv_cmd_logclear(const struct pbl_shell *sh, size_t argc, char **argv) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  for (unsigned i = 0; i < ARRAY_LENGTH(s_file_names); i++) {
    (void)pfs_remove(s_file_names[i]);
  }
  s_num_pending = 0;
  s_loaded = false;
  pbl_mutex_unlock(&s_lock);
  pbl_shell_print(sh, "battery history cleared");
  return 0;
}

PBL_SHELL_SUBCMD_ADD(sub_battery, log, nullptr, "Print the battery history", prv_cmd_log, 0, 0);
PBL_SHELL_SUBCMD_ADD(sub_battery, logclear, nullptr, "Clear the battery history", prv_cmd_logclear,
                     0, 0);
#endif
