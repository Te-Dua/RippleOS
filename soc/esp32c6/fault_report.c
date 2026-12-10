/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! ESP32-C6 crash forensics: reset-cause history and the last fault, both
//! carried across a reboot in .noinit.
//!
//! This lived inside kernel/fault_handling.c behind #if CONFIG_SOC_ESP32C6.
//! None of it is shared logic -- it reads ESP32-C6 registers and writes the
//! USB-Serial-JTAG FIFO directly -- so it belongs with the SoC instead of in a
//! kernel file every platform compiles.

#include "fault_report.h"

#include "console/dbgserial.h"
#include "process_management/arm_thumb_interp.h"
#include "system/reboot_reason.h"

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <pbl/drivers/watchdog/esp32c6.h>
#include <pbl/fs/fs.h>
#include <pbl/kernel/compiler.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/malloc.h>
#include <pbl/kernel/reboot.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#ifdef CONFIG_SHELL
#include <stdio.h>

#include <pbl/services/clock.h>
#include <pbl/shell/shell.h>
#endif

/* Carried across the reboot in .noinit, which startup's bss memset does not
 * touch. main() reports and clears it. This is the only way to find out what
 * faulted when the watch is running on battery: the message below goes to the
 * USB console, and on battery there is nobody listening. */
#define ESP32C6_FAULT_REPORT_MAGIC 0xFA017EDU

Esp32c3FaultReport g_esp32c6_fault_report PBL_SECTION(".noinit");

Esp32c3FaultReport g_esp32c6_fault_sticky PBL_SECTION(".noinit");

#define ESP32C6_RESET_HISTORY_MAGIC 0x9E5E7A1U

Esp32c3ResetHistory g_esp32c6_reset_history PBL_SECTION(".noinit");

Esp32c6ResetDetail g_esp32c6_reset_detail[ESP32C6_RESET_HISTORY_LEN] PBL_SECTION(".noinit");

//! The tick's state when the watchdog caught the last boot hung, if it did.
static struct esp32c6_tick_state s_hang_tick;
static bool s_have_hang_tick;

//! Fills in this boot's entry from whichever record the last one left: the
//! watchdog's, a fault's, or the reason the firmware gave for restarting.
//! Before those are reported, which clears them.
static void prv_record_reset_detail(void) {
  if (g_esp32c6_reset_history.magic != ESP32C6_RESET_HISTORY_MAGIC ||
      g_esp32c6_reset_history.count == 0) {
    return;
  }
  const uint32_t n = g_esp32c6_reset_history.count - 1;
  Esp32c6ResetDetail *d = &g_esp32c6_reset_detail[n % ESP32C6_RESET_HISTORY_LEN];
  *d = (Esp32c6ResetDetail){.cause = g_esp32c6_reset_history.cause[n % ESP32C6_RESET_HISTORY_LEN]};

  RebootReason reason;
  reboot_reason_get(&reason);
  d->reboot_code = reason.code;
  d->data16 = reason.data16;
  if (reason.code == RebootReasonCode_Watchdog) {
    d->pc = reason.watchdog.stuck_task_pc;
    d->lr = reason.watchdog.stuck_task_lr;
    d->wdt_work = reason.watchdog.stuck_task_callback;
  } else {
    d->lr = reason.extra.value;
  }
  if (reason.code == RebootReasonCode_OutOfMemory) {
    d->oom_free = reason.heap_data.free_bytes;
    d->oom_max_free = reason.heap_data.max_free_bytes;
  }
  if (g_esp32c6_fault_report.magic == ESP32C6_FAULT_REPORT_MAGIC) {
    d->reboot_code = (uint8_t)g_esp32c6_fault_report.reason_code;
    d->lr = g_esp32c6_fault_report.lr;
  }
  if (g_esp32c6_hang.magic == ESP32C6_HANG_MAGIC) {
    d->isr_depth = (uint8_t)g_esp32c6_hang.isr_depth;
    d->pc = g_esp32c6_hang.pc;
    d->lr = g_esp32c6_hang.ra;
    d->uptime_s = g_esp32c6_hang.uptime_s;
    memcpy(d->thread, g_esp32c6_hang.thread, sizeof(d->thread) - 1);
    s_hang_tick = g_esp32c6_hang.tick;
    s_have_hang_tick = true;
    g_esp32c6_hang.magic = 0;
  }
}

void esp32c6_record_reset_cause(uint32_t cause) {
  if (g_esp32c6_reset_history.magic != ESP32C6_RESET_HISTORY_MAGIC) {
    g_esp32c6_reset_history = (Esp32c3ResetHistory) {
      .magic = ESP32C6_RESET_HISTORY_MAGIC,
    };
  }

  const uint32_t n = g_esp32c6_reset_history.count;
  g_esp32c6_reset_history.cause[n % ESP32C6_RESET_HISTORY_LEN] = (uint8_t)(cause & 0x3f);
  g_esp32c6_reset_history.count = n + 1;
}

#define ESP32C6_RESET_CAUSE_BROWNOUT 0x0f

bool g_esp32c6_brownout_backoff;

//! Counted over a window rather than as a trailing run: a host attached to the
//! USB console resets the chip every time it opens the port, stamping 0x15
//! between the brownouts, and a strict run would then never exceed one.
#define ESP32C6_BROWNOUT_WINDOW 6

uint32_t esp32c6_recent_brownouts(void) {
  if (g_esp32c6_reset_history.magic != ESP32C6_RESET_HISTORY_MAGIC) {
    return 0;
  }

  const uint32_t total = g_esp32c6_reset_history.count;
  const uint32_t have = (total < ESP32C6_RESET_HISTORY_LEN) ? total : ESP32C6_RESET_HISTORY_LEN;
  const uint32_t window = (have < ESP32C6_BROWNOUT_WINDOW) ? have : ESP32C6_BROWNOUT_WINDOW;
  uint32_t n = 0;

  for (uint32_t i = 0; i < window; i++) {
    const uint32_t idx = (total - 1 - i) % ESP32C6_RESET_HISTORY_LEN;
    if (g_esp32c6_reset_history.cause[idx] == ESP32C6_RESET_CAUSE_BROWNOUT) {
      n++;
    }
  }

  return n;
}
void esp32c6_report_last_fault(void) {
  if (g_esp32c6_fault_report.magic != ESP32C6_FAULT_REPORT_MAGIC) {
    return;
  }

  PBL_LOG_ERR("[fault] previous boot faulted: code=%u lr=0x%08x (%u in a row)",
              (unsigned)g_esp32c6_fault_report.reason_code,
              (unsigned)g_esp32c6_fault_report.lr,
              (unsigned)g_esp32c6_fault_report.count);

  g_esp32c6_fault_report.magic = 0;
}

void esp32c6_report_reset_history(void) {
  if (g_esp32c6_reset_history.magic != ESP32C6_RESET_HISTORY_MAGIC ||
      g_esp32c6_reset_history.count < 2) {
    return;
  }

  const uint32_t total = g_esp32c6_reset_history.count;
  const uint32_t shown = (total < ESP32C6_RESET_HISTORY_LEN) ? total : ESP32C6_RESET_HISTORY_LEN;

  /* Oldest first. Codes are RTC_CNTL_RESET_STATE_REG & 0x3F; 0x0f is brownout,
   * 0x15 a USB-serial-JTAG reset from the host, 0x03/0x0c a software reset. */
  char buf[3 * ESP32C6_RESET_HISTORY_LEN + 1];
  const char hex[] = "0123456789abcdef";
  unsigned pos = 0;
  for (uint32_t i = 0; i < shown; i++) {
    const uint32_t idx = (total - shown + i) % ESP32C6_RESET_HISTORY_LEN;
    const uint8_t c = g_esp32c6_reset_history.cause[idx];
    buf[pos++] = hex[(c >> 4) & 0xf];
    buf[pos++] = hex[c & 0xf];
    buf[pos++] = ' ';
  }
  buf[pos] = '\0';

  PBL_LOG_ERR("[resets] %u total, last %u: %s", (unsigned)total, (unsigned)shown, buf);
}

void esp32c6_report_reboot_reason(void) {
  RebootReason reason;

  reboot_reason_get(&reason);
  if (reason.code == RebootReasonCode_Unknown && !reason.restarted_safely) {
    return;
  }

  /* Codes are RebootReasonCode: 16 watchdog, 17 assert, 18 stack overflow,
   * 19 hard fault, 23 event queue full, 25 out of memory. The two words after
   * it are whichever arm of the union the code selects -- the stuck task's PC
   * and LR for a watchdog, the pushing LR and the current event for a full
   * queue, the allocating LR and the heap for an OOM. */
  PBL_LOG_ERR("[reboot] code=%u safe=%u data=0x%04x 0x%08x 0x%08x", (unsigned)reason.code,
              (unsigned)reason.restarted_safely, (unsigned)reason.data16,
              (unsigned)reason.watchdog.stuck_task_pc, (unsigned)reason.watchdog.stuck_task_lr);

  /* Or reboot_reason_set() refuses to record the next one. */
  reboot_reason_clear();
}

void riscv_soc_fault_record(RebootReasonCode reason_code, uint32_t lr) {
  g_esp32c6_fault_report = (Esp32c3FaultReport) {
    .magic = ESP32C6_FAULT_REPORT_MAGIC,
    .reason_code = reason_code,
    .lr = lr,
    .count = (g_esp32c6_fault_report.magic == ESP32C6_FAULT_REPORT_MAGIC)
                 ? (g_esp32c6_fault_report.count + 1) : 1,
  };

  /* Second copy that main() does not clear, so the reason code is still
   * readable long after the reboot this fault is about to cause. */
  g_esp32c6_fault_sticky = (Esp32c3FaultReport) {
    .magic = ESP32C6_FAULT_REPORT_MAGIC,
    .reason_code = reason_code,
    .lr = lr,
    .count = (g_esp32c6_fault_sticky.magic == ESP32C6_FAULT_REPORT_MAGIC)
                 ? (g_esp32c6_fault_sticky.count + 1) : 1,
  };

  /* USB Serial/JTAG at 0x6000f000 on this part, not the C3's 0x60043000.
   * CONF0 is +4 (bit1 = txfifo_empty, bit0 = txfifo_flush).
   *
   * This is the fault reporting path, so a wrong base here is the worst
   * possible place for one: the watch would fault and then say nothing about
   * it, which reads as a hang rather than a crash. */
# define UJTAG_FIFO  (*(volatile uint32_t *)0x6000F000)
# define UJTAG_CONF0 (*(volatile uint32_t *)0x6000F004)
# define UJTAG_PUTC(c) do { \
    for (int _i = 0; _i < 100000; _i++) { if (UJTAG_CONF0 & 2) break; } \
    UJTAG_FIFO = (c); UJTAG_CONF0 |= 1; \
  } while (0)
  { const char *m = "\r\n*** FAULT code=";
    while (*m) UJTAG_PUTC(*m++);
    const char hex[] = "0123456789abcdef";
    UJTAG_PUTC(hex[(reason_code >> 4) & 0xf]); UJTAG_PUTC(hex[reason_code & 0xf]);
    m = " lr=0x"; while (*m) UJTAG_PUTC(*m++);
    UJTAG_PUTC(hex[(lr >> 28) & 0xf]); UJTAG_PUTC(hex[(lr >> 24) & 0xf]);
    UJTAG_PUTC(hex[(lr >> 20) & 0xf]); UJTAG_PUTC(hex[(lr >> 16) & 0xf]);
    UJTAG_PUTC(hex[(lr >> 12) & 0xf]); UJTAG_PUTC(hex[(lr >> 8) & 0xf]);
    UJTAG_PUTC(hex[(lr >> 4) & 0xf]); UJTAG_PUTC(hex[lr & 0xf]);
    UJTAG_PUTC('\r'); UJTAG_PUTC('\n');
    /* Reboot instead of spinning here. Hanging leaves the watch dead with no
     * way back, and the message above only reaches anyone with the USB console
     * attached -- on battery the watch just silently freezes. Go straight to
     * the hard reset rather than through kernel_fault(): an assert there takes
     * pbl_panic(), and this board takes no core dump. */
    pbl_reboot_emergency(); }
}

void esp32c6_brownout_backoff_wait(void) {
  /* A brownout leaves this board looping: every boot walks straight into the
   * display fill, the largest current step there is, and browns out again a
   * second later. Nothing but unplugging it breaks that. Wait before bringing
   * the display up so the supply has time to recover, and back off further the
   * longer it has been failing. Must run before esp32c6_record_reset_cause()
   * adds this boot's own cause. */
  const uint32_t brownouts = esp32c6_recent_brownouts();

  if (brownouts < 2) {
    return;
  }

  const uint32_t secs = (brownouts > 6 ? 6 : brownouts) * 5;
  char line[] = "[brownout] backing off XX s\r\n";

  g_esp32c6_brownout_backoff = true;
  line[23] = '0' + (char)((secs / 10) % 10);
  line[24] = '0' + (char)(secs % 10);
  extern void rv_puts(const char *s);
  rv_puts(line);

  for (uint32_t i = 0; i < secs * 10; i++) {
    pbl_busy_wait_us(100000);
  }
}

/* The .noinit history above is lost with power, so a battery run that ends
 * flat takes the cause of every reboot in it along. A copy of each boot's
 * detail goes to flash once the file system is up. */
#define RESET_LOG_FILE     "/resetlog"
#define RESET_LOG_RECORDS  32
#define RESET_LOG_MAGIC    0x8E5E7106U
#define RESET_LOG_DELAY_MS (10U * 1000U)

typedef struct {
  uint32_t magic;
  uint32_t seq;
  uint32_t time; //!< Wall clock when saved; 2010 until the phone sets it after a power loss
  Esp32c6ResetDetail detail;
} ResetLogRecord;

//! Calls @p cb on each record, in file order. Returns the highest sequence number + 1.
static uint32_t prv_reset_log_scan(void (*cb)(const ResetLogRecord *rec, void *arg), void *arg) {
  struct pbl_fs_file fd;
  if (pbl_fs_open(&fd, RESET_LOG_FILE, PBL_FS_O_READ) < 0) {
    return 0;
  }
  uint32_t next_seq = 0;
  ResetLogRecord rec;
  for (uint32_t i = 0; i < RESET_LOG_RECORDS; i++) {
    if (pbl_fs_read(&fd, &rec, sizeof(rec)) != (ssize_t)sizeof(rec)) {
      break;
    }
    if (rec.magic != RESET_LOG_MAGIC) {
      continue;
    }
    if (rec.seq + 1 > next_seq) {
      next_seq = rec.seq + 1;
    }
    if (cb) {
      cb(&rec, arg);
    }
  }
  pbl_fs_close(&fd);
  return next_seq;
}

static void prv_reset_log_save(struct pbl_work *work) {
  if (g_esp32c6_reset_history.magic != ESP32C6_RESET_HISTORY_MAGIC ||
      g_esp32c6_reset_history.count == 0) {
    return;
  }
  const size_t size = RESET_LOG_RECORDS * sizeof(ResetLogRecord);
  ResetLogRecord *recs = pbl_malloc(size);
  if (recs == nullptr) {
    PBL_LOG_ERR("No memory for the reset log");
    return;
  }

  // Flash is not rewritten in place: a slot written twice reads back as both records ANDed
  // together. Each save writes a new version of the whole ring instead.
  memset(recs, 0xff, size);
  struct pbl_fs_file fd;
  if (pbl_fs_open(&fd, RESET_LOG_FILE, PBL_FS_O_READ) == 0) {
    if (pbl_fs_size(&fd) != (off_t)size || pbl_fs_read(&fd, recs, size) != (ssize_t)size) {
      // Written with another record layout: start over
      memset(recs, 0xff, size);
    }
    pbl_fs_close(&fd);
  }

  const uint32_t n = g_esp32c6_reset_history.count - 1;
  const uint32_t seq = prv_reset_log_scan(nullptr, nullptr);
  recs[seq % RESET_LOG_RECORDS] = (ResetLogRecord){
    .magic = RESET_LOG_MAGIC,
    .seq = seq,
    .time = (uint32_t)pbl_realtime(),
    .detail = g_esp32c6_reset_detail[n % ESP32C6_RESET_HISTORY_LEN],
  };

  int ret = pbl_fs_open(&fd, RESET_LOG_FILE, PBL_FS_O_REPLACE | PBL_FS_O_CREATE);
  if (ret == 0) {
    ret = pbl_fs_truncate(&fd, size);
    if (ret == 0 && pbl_fs_write(&fd, recs, size) != (ssize_t)size) {
      ret = -EIO;
    }
    const int close_ret = pbl_fs_close(&fd);
    if (ret == 0) {
      ret = close_ret;
    }
  }
  if (ret < 0) {
    PBL_LOG_ERR("Could not write the reset log: %d", ret);
  }
  pbl_free(recs);
}

static PBL_DELAYED_WORK_DEFINE(s_reset_log_work, prv_reset_log_save);

void esp32c6_report_boot_diagnostics(void) {
  /* Reported here rather than beside the boot banner: the banner is written
   * before the USB Serial/JTAG re-enumerates, so in a fast reboot loop -- which
   * is exactly when this matters -- those bytes are lost. */
  extern uint32_t g_esp32c6_reset_cause;

  esp32c6_record_reset_cause(g_esp32c6_reset_cause);
  prv_record_reset_detail();
  esp32c6_report_last_fault();
  esp32c6_report_reset_history();
  esp32c6_report_reboot_reason();
  // A guest app that wedges the watch faults nothing and logs nothing -- the USB endpoint stops
  // being drained, so the interpreter's heartbeat never reaches a host. Its breadcrumb does.
  arm_interp_report_last_crumb();

  pbl_delayed_work_schedule(&pbl_sys_workq, &s_reset_log_work, PBL_MSEC(RESET_LOG_DELAY_MS));
}

#ifdef CONFIG_SHELL
static const char *prv_cause_name(uint8_t cause) {
  switch (cause) {
    case 0x01: return "power on";
    case 0x03: return "software";
    case 0x0c: return "software cpu";
    case 0x0f: return "brownout";
    case 0x10: return "rtc watchdog";
    case 0x12: return "super watchdog";
    case 0x15: return "usb host";
    default:   return "";
  }
}

#define CODES_HELP                                                                        \
  "code is the RebootReasonCode, 16 watchdog, 17 assert, 19 hard fault, 23 event queue, " \
  "25 out of memory"

static void prv_print_detail(const struct pbl_shell *sh, const char *prefix,
                             const Esp32c6ResetDetail *d) {
  pbl_shell_print(sh, "%s 0x%02x %-14s code %2u pc 0x%08" PRIx32 " lr 0x%08" PRIx32, prefix,
                  d->cause, prv_cause_name(d->cause), d->reboot_code, d->pc, d->lr);
  if (d->isr_depth != 0) {
    pbl_shell_print(sh, "    hung in %s%.*s after %" PRIu32 " s up",
                    d->isr_depth > 1 ? "an interrupt over " : "", (int)sizeof(d->thread), d->thread,
                    d->uptime_s);
  }
  if (d->reboot_code == RebootReasonCode_OutOfMemory) {
    pbl_shell_print(sh, "    out of memory asking for %u bytes, %u free, largest block %u",
                    d->data16, d->oom_free, d->oom_max_free);
  } else if (d->reboot_code == RebootReasonCode_Watchdog) {
    pbl_shell_print(sh, "    tasks fed 0x%02x of active 0x%02x, work 0x%08" PRIx32,
                    d->data16 & 0xffU, d->data16 >> 8, d->wdt_work);
  }
}

static void prv_print_tick(const struct pbl_shell *sh, const char *title,
                           const struct esp32c6_tick_state *t) {
  pbl_shell_print(sh, "%s", title);
  pbl_shell_print(sh, "    now 0x%016" PRIx64 " event 0x%016" PRIx64 " target 0x%016" PRIx64,
                  t->now, t->event_at, t->target);
  pbl_shell_print(sh,
                  "    ena %" PRIu32 " raw %" PRIu32 " line en 0x%08" PRIx32 " pend 0x%08" PRIx32
                  " ticks %" PRIu32 " next %" PRIu32,
                  t->int_ena, t->int_raw, t->line_enable, t->line_pending, t->ticks, t->next_ticks);
}

static int prv_cmd_resets(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (g_esp32c6_reset_history.magic != ESP32C6_RESET_HISTORY_MAGIC) {
    return 0;
  }
  const uint32_t total = g_esp32c6_reset_history.count;
  const uint32_t shown = total < ESP32C6_RESET_HISTORY_LEN ? total : ESP32C6_RESET_HISTORY_LEN;

  pbl_shell_print(sh, "newest first; " CODES_HELP);
  for (uint32_t i = 0; i < shown; i++) {
    const uint32_t n = total - 1 - i;
    char prefix[12];
    snprintf(prefix, sizeof(prefix), "#%" PRIu32, n);
    prv_print_detail(sh, prefix, &g_esp32c6_reset_detail[n % ESP32C6_RESET_HISTORY_LEN]);
  }
  if (s_have_hang_tick) {
    prv_print_tick(sh, "tick at the last hang:", &s_hang_tick);
  }
  if (g_esp32c6_tick_rescue.magic == ESP32C6_TICK_RESCUE_MAGIC) {
    char title[48];
    snprintf(title, sizeof(title),
             "tick restarted %" PRIu32 "x, first at %" PRIu32 " s:", g_esp32c6_tick_rescue.count,
             g_esp32c6_tick_rescue.first_uptime_s);
    prv_print_tick(sh, title, &g_esp32c6_tick_rescue.first);
  }
  return 0;
}

typedef struct {
  const struct pbl_shell *sh;
  uint32_t seq;
} ResetLogPrint;

static void prv_reset_log_find(const ResetLogRecord *rec, void *arg) {
  ResetLogPrint *p = arg;
  if (rec->seq == p->seq) {
    char prefix[TIME_STRING_BUFFER_SIZE];
    time_t_to_string(prefix, (time_t)rec->time);
    prv_print_detail(p->sh, prefix, &rec->detail);
  }
}

static int prv_cmd_resetlog(const struct pbl_shell *sh, size_t argc, char **argv) {
  const uint32_t next_seq = prv_reset_log_scan(nullptr, nullptr);
  const uint32_t first = next_seq > RESET_LOG_RECORDS ? next_seq - RESET_LOG_RECORDS : 0;

  pbl_shell_print(sh, "oldest first; " CODES_HELP);
  for (uint32_t seq = first; seq < next_seq; seq++) {
    ResetLogPrint p = {.sh = sh, .seq = seq};
    (void)prv_reset_log_scan(prv_reset_log_find, &p);
  }
  return 0;
}

PBL_SHELL_SUBCMD_ADD(sub_sys, resets, nullptr, "Recent resets and where each came from",
                     prv_cmd_resets, 0, 0);
static int prv_cmd_tick_lose(const struct pbl_shell *sh, size_t argc, char **argv) {
  extern void esp32c6_systimer_lose_alarm(void);
  esp32c6_systimer_lose_alarm();
  return 0;
}

PBL_SHELL_SUBCMD_ADD(sub_sys, tick_lose, nullptr, "Lose the tick's alarm, as a field hang does",
                     prv_cmd_tick_lose, 0, 0);
PBL_SHELL_SUBCMD_ADD(sub_sys, resetlog, nullptr, "Reset causes saved in flash, across power loss",
                     prv_cmd_resetlog, 0, 0);
#endif
