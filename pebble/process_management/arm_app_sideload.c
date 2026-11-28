/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "arm_app_sideload.h"
#include "arm_hello_bin.h"

#include "console/dbgserial.h"
#include <pbl/shell/shell.h>
#include <pbl/kernel/malloc.h>
#include "kernel/util/segment.h"
#include "pebble_process_info.h"
#include "pebble_process_md.h"
#include "arm_thumb_interp.h"
#include "process_loader.h"
#include "process_management/app_manager.h"

#include "pbl/services/app_cache.h"
#include "pbl/services/blob_db/app_db.h"

#include "pbl/services/process_management/app_storage.h"
#include "pbl/util/uuid.h"
#if defined(CONFIG_BOARD_QEMU_RISCV)
#include "../../drivers/display/qemu_riscv_pbw.h"
#endif
#include "resource/resource_storage.h"
#include "resource/resource_storage_file.h"
#include <pbl/logging/logging.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/fatal.h>

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

PBL_LOG_MODULE_DECLARE(service_process_management, CONFIG_SERVICE_PROCESS_MANAGEMENT_LOG_LEVEL);

extern const void *const g_pbl_system_tbl[];

static_assert(offsetof(PebbleProcessInfo, load_size_hi) == 0x82, "PebbleProcessInfo layout changed");

#define HELLO_PROBE_BUF 32768

static AppInstallId s_hello_id = INSTALL_ID_INVALID;

static void prv_log_line(const char *line) {
  dbgserial_putstr(line);
  PBL_LOG_INFO("%s", line);
}

static bool prv_write_named_file(const char *name, const uint8_t *data, size_t size) {
  char path[PBL_FS_NAME_MAX + 2];
  snprintf(path, sizeof(path), "/%s", name);
  (void)pbl_fs_unlink(path);

  struct pbl_fs_file fd;
  int ret = pbl_fs_open(&fd, path, PBL_FS_O_RDWR | PBL_FS_O_CREATE);
  if (ret == 0) {
    ret = pbl_fs_truncate(&fd, (off_t)size);
    if (ret < 0) {
      pbl_fs_close(&fd);
    }
  }
  if (ret < 0) {
    PBL_LOG_ERR("arm_load: open(%s) failed %d", path, ret);
    return false;
  }
  const ssize_t written = pbl_fs_write(&fd, data, size);
  pbl_fs_close(&fd);
  if (written != (ssize_t)size) {
    PBL_LOG_ERR("arm_load: write(%s) wrote %d, want %zu", path, (int)written, size);
    return false;
  }
  return true;
}

static bool prv_write_app_file(AppInstallId id, const uint8_t *data, size_t size) {
  char name[APP_FILENAME_MAX_LENGTH];
  app_storage_get_file_name(name, sizeof(name), id, PebbleTask_App);
  return prv_write_named_file(name, data, size);
}

static bool prv_write_res_file(AppInstallId id, const uint8_t *data, size_t size) {
  if (size == 0) {
    return true;
  }
  char name[APP_RESOURCE_FILENAME_MAX_LENGTH + 1];
  resource_storage_get_file_name(name, sizeof(name), id);
  return prv_write_named_file(name, data, size);
}

static bool prv_install_bin(const uint8_t *src_bin, size_t bin_len, const uint8_t *src_res,
                            size_t res_len, AppInstallId *id_out) {
  if (!src_bin || bin_len < sizeof(PebbleProcessInfo)) {
    PBL_LOG_ERR("arm_load: bin too small (%zu)", bin_len);
    return false;
  }

  uint8_t *bin = pbl_malloc(bin_len);
  if (!bin) {
    PBL_LOG_ERR("arm_load: bin copy alloc failed");
    return false;
  }
  memcpy(bin, src_bin, bin_len);

  PebbleProcessInfo info;
  memcpy(&info, bin, sizeof(info));
  if (strncmp(info.header, "PBLAPP", 6) != 0) {
    PBL_LOG_ERR("arm_load: bin missing PBLAPP header");
    pbl_free(bin);
    return false;
  }

  // Store apps may be built against a newer SDK minor than this firmware.
  if (info.sdk_version.major == PROCESS_INFO_CURRENT_SDK_VERSION_MAJOR &&
      info.sdk_version.minor > PROCESS_INFO_CURRENT_SDK_VERSION_MINOR) {
    info.sdk_version.minor = PROCESS_INFO_CURRENT_SDK_VERSION_MINOR;
    memcpy(bin, &info, sizeof(info));
  }

  Uuid uuid;
  memcpy(&uuid, &info.uuid, sizeof(uuid));

  // Re-inserting a UUID app_db already holds counts as an upgrade: the install
  // manager queues a pending deletion for that id, which lands after this
  // function returns and wipes the cache entry written below. The app then
  // looks binary-less and launching it starts App Fetch instead. Insert only
  // when the app is genuinely new.
  AppInstallId id = app_db_get_install_id_for_uuid(&uuid);
  if (!app_install_id_from_app_db(id)) {
    AppDBEntry db = {
        .uuid = uuid,
        .info_flags = info.flags,
        .sdk_version = info.sdk_version,
        .app_version = info.process_version,
    };
    strncpy(db.name, info.name, sizeof(db.name));

    const status_t rv = app_db_insert((const uint8_t *)&uuid, sizeof(Uuid),
                                      (const uint8_t *)&db, sizeof(db));
    if (rv != S_SUCCESS) {
      PBL_LOG_ERR("arm_load: app_db_insert failed %" PRId32, (int32_t)rv);
      pbl_free(bin);
      return false;
    }

    id = app_db_get_install_id_for_uuid(&uuid);
  }

  if (!app_install_id_from_app_db(id)) {
    PBL_LOG_ERR("arm_load: bad install id %" PRId32, id);
    pbl_free(bin);
    return false;
  }

  const bool ok = prv_write_app_file(id, bin, bin_len) &&
                  prv_write_res_file(id, src_res, res_len);
  pbl_free(bin);
  if (!ok) {
    return false;
  }

  // Without a cache entry the launcher decides the binary is missing and starts
  // App Fetch to pull it from the phone, which has never heard of this app.
  const status_t cache_rv = app_cache_add_entry(id, (uint32_t)(bin_len + res_len));
  if (FAILED(cache_rv)) {
    PBL_LOG_ERR("arm_load: app_cache_add_entry failed %" PRId32, cache_rv);
    return false;
  }

  char line[96];
  dbgserial_putstr_fmt(line, sizeof(line),
                       "[rv] arm_load: installed '%s' id=%" PRId32 "%s", info.name, id,
                       (info.flags & PROCESS_INFO_WATCH_FACE) ? " watchface" : "");
  *id_out = id;
  return true;
}

static bool prv_probe_load(AppInstallId id) {
  PebbleProcessInfo info;
  const AppStorageGetAppInfoResult info_rv =
      app_storage_get_process_info(&info, NULL, id, PebbleTask_App);
  if (info_rv != GET_APP_INFO_SUCCESS) {
    PBL_LOG_ERR("arm_load: get_process_info failed %d", (int)info_rv);
    return false;
  }

  char line[120];
  dbgserial_putstr_fmt(line, sizeof(line),
                       "[rv] arm_load: header '%s' sdk %u.%u load=%u off=0x%x reloc=%" PRIu32,
                       info.name, info.sdk_version.major, info.sdk_version.minor,
                       info.load_size, (unsigned)info.offset, info.num_reloc_entries);

  uint8_t *buf = pbl_zalloc(HELLO_PROBE_BUF);
  if (!buf) {
    PBL_LOG_ERR("arm_load: probe buffer alloc failed");
    return false;
  }

  PebbleProcessMdFlash md;
  process_metadata_init_with_flash_header(&md, &info, id, PebbleTask_App, NULL);

  MemorySegment dest = {
      .start = buf,
      .end = buf + HELLO_PROBE_BUF,
  };
  void *const load_base = buf;
  void *const entry = process_loader_load(&md.common, PebbleTask_App, &dest);

  bool ok = (entry != NULL);
  if (!ok) {
    prv_log_line("[rv] arm_load: process_loader_load FAILED");
    pbl_free(buf);
    return false;
  }

  const uintptr_t expected_entry = (uintptr_t)load_base + info.offset + 1;
  uint32_t jump_table = 0;
  memcpy(&jump_table, (uint8_t *)load_base + info.sym_table_addr, sizeof(jump_table));

  const bool entry_ok = ((uintptr_t)entry == expected_entry);
  const bool jt_ok = (jump_table == (uint32_t)(uintptr_t)&g_pbl_system_tbl);
  ok = entry_ok && jt_ok;

  dbgserial_putstr_fmt(line, sizeof(line),
                       "[rv] arm_load: %s id=%" PRId32 " entry=%p jt=%s virt=%u",
                       ok ? "OK" : "MISMATCH", id, entry, jt_ok ? "ok" : "bad",
                       info.virtual_size);
  PBL_LOG_INFO("arm_load %s id=%" PRId32 " entry=%p", ok ? "OK" : "MISMATCH", id, entry);
  // From here a wedge inside the guest leaves no console trace; the breadcrumb is what is left.
  arm_interp_crumb_start(id);

  pbl_free(buf);
  return ok;
}

#if defined(CONFIG_BOARD_QEMU_RISCV)
static uint16_t prv_le16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t prv_le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool prv_zip_find(const uint8_t *zip, size_t zip_len, const char *want, const uint8_t **out,
                         size_t *out_len) {
  const size_t want_len = strlen(want);
  size_t off = 0;
  while (off + 30 <= zip_len) {
    if (prv_le32(zip + off) != 0x04034b50u) {
      return false;
    }
    const uint16_t flags = prv_le16(zip + off + 6);
    const uint16_t method = prv_le16(zip + off + 8);
    const uint32_t comp_size = prv_le32(zip + off + 18);
    const uint32_t uncomp_size = prv_le32(zip + off + 22);
    const uint16_t name_len = prv_le16(zip + off + 26);
    const uint16_t extra_len = prv_le16(zip + off + 28);
    const size_t data_off = off + 30 + name_len + extra_len;
    if (data_off + comp_size > zip_len) {
      return false;
    }
    if (name_len == want_len && memcmp(zip + off + 30, want, want_len) == 0) {
      if ((flags & 0x8) != 0 || method != 0 || comp_size != uncomp_size) {
        PBL_LOG_ERR("arm_load: %s is compressed; only stored .pbw is supported", want);
        return false;
      }
      *out = zip + data_off;
      *out_len = uncomp_size;
      return true;
    }
    off = data_off + comp_size;
  }
  return false;
}

static bool prv_pbw_pick_platform(const uint8_t *zip, size_t zip_len, const uint8_t **bin,
                                  size_t *bin_len, const uint8_t **res, size_t *res_len,
                                  const char **plat_out) {
  static const char *const plats[] = {"flint", "diorite", "basalt", "chalk"};
  for (size_t i = 0; i < sizeof(plats) / sizeof(plats[0]); i++) {
    char bin_name[32];
    char res_name[40];
    sniprintf(bin_name, sizeof(bin_name), "%s/pebble-app.bin", plats[i]);
    if (!prv_zip_find(zip, zip_len, bin_name, bin, bin_len)) {
      continue;
    }
    sniprintf(res_name, sizeof(res_name), "%s/app_resources.pbpack", plats[i]);
    if (!prv_zip_find(zip, zip_len, res_name, res, res_len)) {
      *res = NULL;
      *res_len = 0;
    }
    *plat_out = plats[i];
    return true;
  }
  return false;
}

static bool prv_install_zip(const uint8_t *zip, size_t size, AppInstallId *id_out) {
  const uint8_t *bin = NULL;
  const uint8_t *res = NULL;
  size_t bin_len = 0;
  size_t res_len = 0;
  const char *plat = NULL;
  if (!prv_pbw_pick_platform(zip, size, &bin, &bin_len, &res, &res_len, &plat)) {
    prv_log_line("[rv] arm_load: no pebble-app.bin in opt/pebble/pbw");
    return false;
  }

  char line[80];
  dbgserial_putstr_fmt(line, sizeof(line), "[rv] arm_load: pbw %s slice %zu+%zu", plat, bin_len,
                       res_len);
  return prv_install_bin(bin, bin_len, res, res_len, id_out) && prv_probe_load(*id_out);
}

static bool prv_install_fwcfg_pbw(AppInstallId *id_out) {
  size_t cap_len = 0;
  const uint8_t *cap = qemu_riscv_fwcfg_pbw(&cap_len);
  if (!cap || cap_len == 0) {
    return false;
  }
  return prv_install_zip(cap, cap_len, id_out);
}
#endif

static bool prv_run(void) {
#if defined(CONFIG_BOARD_QEMU_RISCV)
  // A store .pbw on the QEMU command line is the app to install. Skip the
  // embedded fixture so it cannot become the default watchface.
  size_t pbw_len = 0;
  if (qemu_riscv_fwcfg_pbw(&pbw_len) && pbw_len > 0) {
    AppInstallId pbw_id = INSTALL_ID_INVALID;
    if (prv_install_fwcfg_pbw(&pbw_id)) {
      s_hello_id = pbw_id;
      return true;
    }
    prv_log_line("[rv] arm_load: fw_cfg pbw install FAILED");
    s_hello_id = INSTALL_ID_INVALID;
    return false;
  }
#endif

  AppInstallId id = INSTALL_ID_INVALID;
  if (!prv_install_bin(g_arm_hello_bin, g_arm_hello_bin_len, g_arm_hello_res, g_arm_hello_res_len,
                       &id)) {
    prv_log_line("[rv] arm_load: fixture install FAILED");
    s_hello_id = INSTALL_ID_INVALID;
    return false;
  }

  if (!prv_probe_load(id)) {
    s_hello_id = INSTALL_ID_INVALID;
    return false;
  }

  s_hello_id = id;
  return true;
}

AppInstallId arm_app_sideload_install_id(void) {
  return s_hello_id;
}

void arm_app_sideload_init(void) {
  (void)prv_run();
}

static int prv_cmd_load(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (s_hello_id == INSTALL_ID_INVALID && !prv_run()) {
    pbl_shell_print(sh, "FAILED");
    return -1;
  }
  app_manager_put_launch_app_event(&(AppLaunchEventConfig){.id = s_hello_id});
  return 0;
}

#ifdef CONFIG_BOARD_QEMU_RISCV
static int prv_cmd_install(const struct pbl_shell *sh, size_t argc, char **argv) {
  AppInstallId id = INSTALL_ID_INVALID;
  if (!prv_install_fwcfg_pbw(&id)) {
    pbl_shell_print(sh, "FAILED");
    return -1;
  }
  s_hello_id = id;
  return 0;
}
#endif

static const struct pbl_shell_cmd sub_arm[] = {
  PBL_SHELL_CMD(load, nullptr, "Install and launch the bundled ARM app", prv_cmd_load),
#ifdef CONFIG_BOARD_QEMU_RISCV
  PBL_SHELL_CMD(install, nullptr, "Install the .pbw from fw_cfg", prv_cmd_install),
#endif
  PBL_SHELL_SUBCMD_SET_END,
};

PBL_SHELL_CMD_REGISTER(arm, sub_arm, "Interpreted ARM apps", nullptr);
