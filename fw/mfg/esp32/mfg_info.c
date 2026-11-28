/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/drivers/flash.h>

#include <flash_region/flash_region.h>
#include <mfg/mfg_info.h>

#define CURRENT_DATA_VERSION 0

typedef struct {
  uint32_t data_version;

  uint32_t color;
  char model[MFG_INFO_MODEL_STRING_LENGTH]; //!< Null terminated model string
  uint8_t vibe_cali; //!< Vibration motor trim, MFG_INFO_VIBE_CALI_INVALID if unset
} MfgData;

static void prv_update_struct(const MfgData *data) {
  pbl_flash_erase(FLASH, FLASH_REGION_MFG_INFO_BEGIN, SUBSECTOR_SIZE_BYTES);
  pbl_flash_write(FLASH, FLASH_REGION_MFG_INFO_BEGIN, (const uint8_t *)data, sizeof(*data));
}

// No stored mfg info to read: the watch is flashed as a single image and
// cannot write flash, so FLASH_REGION_MFG_INFO_BEGIN holds firmware bytes.
// Their first word is zero, which matches CURRENT_DATA_VERSION, so reading
// them would look valid and report colour 0 (WATCH_INFO_COLOR_UNKNOWN). The
// compile-time values are always used instead.
static MfgData prv_fetch_struct(void) {
  MfgData result = {
    .data_version = CURRENT_DATA_VERSION,
    .vibe_cali = MFG_INFO_VIBE_CALI_INVALID,
  };

#ifdef CONFIG_ESP32C3_PRESENT_AS_CHALK
  // The colour IS the model: watch_info_get_model() is a plain switch over it,
  // so a Pebble Round 2 colour here would contradict the Spalding advertised
  // elsewhere and leave the phone with two different answers.
  result.color = WATCH_INFO_COLOR_TIME_ROUND_SILVER_14;
#elifdef CONFIG_QEMU_WATCH_COLOR_PR2_BLACK_20
  result.color = WATCH_INFO_COLOR_COREDEVICES_PR2_BLACK_20;
#elifdef CONFIG_QEMU_WATCH_COLOR_PR2_SILVER_14
  result.color = WATCH_INFO_COLOR_COREDEVICES_PR2_SILVER_14;
#elifdef CONFIG_QEMU_WATCH_COLOR_PR2_SILVER_20
  result.color = WATCH_INFO_COLOR_COREDEVICES_PR2_SILVER_20;
#elifdef CONFIG_QEMU_WATCH_COLOR_PR2_GOLD_14
  result.color = WATCH_INFO_COLOR_COREDEVICES_PR2_GOLD_14;
#elifdef CONFIG_QEMU_WATCH_COLOR_PT2_BLACK_GREY
  result.color = WATCH_INFO_COLOR_COREDEVICES_PT2_BLACK_GREY;
#elifdef CONFIG_QEMU_WATCH_COLOR_PT2_BLACK_RED
  result.color = WATCH_INFO_COLOR_COREDEVICES_PT2_BLACK_RED;
#elifdef CONFIG_QEMU_WATCH_COLOR_PT2_SILVER_BLUE
  result.color = WATCH_INFO_COLOR_COREDEVICES_PT2_SILVER_BLUE;
#elifdef CONFIG_QEMU_WATCH_COLOR_PT2_SILVER_GREY
  result.color = WATCH_INFO_COLOR_COREDEVICES_PT2_SILVER_GREY;
#elifdef CONFIG_QEMU_WATCH_COLOR_P2D_BLACK
  result.color = WATCH_INFO_COLOR_COREDEVICES_P2D_BLACK;
#elifdef CONFIG_QEMU_WATCH_COLOR_P2D_WHITE
  result.color = WATCH_INFO_COLOR_COREDEVICES_P2D_WHITE;
#else
  result.color = WATCH_INFO_COLOR_UNKNOWN;
#endif

#ifdef CONFIG_ESP32C3_PRESENT_AS_CHALK
  strncpy(result.model, "spalding", sizeof(result.model));
#elifdef CONFIG_ESP32C6_PRESENT_AS_BASALT
  strncpy(result.model, "snowy_dvt", sizeof(result.model));
#elifdef CONFIG_SOC_ESP32C6
  strncpy(result.model, "robert", sizeof(result.model));
#else
  // Reported to the phone and shown in Settings; "qemu" is misleading on real
  // hardware.
  strncpy(result.model, "gabbro", sizeof(result.model));
#endif
  result.model[MFG_INFO_MODEL_STRING_LENGTH - 1] = '\0';

  return result;
}

WatchInfoColor mfg_info_get_watch_color(void) {
  return prv_fetch_struct().color;
}

void mfg_info_set_watch_color(WatchInfoColor color) {
  MfgData data = prv_fetch_struct();
  data.color = color;
  prv_update_struct(&data);
}

void mfg_info_get_model(char *buffer) {
  MfgData data = prv_fetch_struct();
  strcpy(buffer, data.model);
}

void mfg_info_set_model(const char *model) {
  MfgData data = prv_fetch_struct();
  strncpy(data.model, model, sizeof(data.model));
  data.model[MFG_INFO_MODEL_STRING_LENGTH - 1] = '\0';
  prv_update_struct(&data);
}

uint8_t mfg_info_get_vibe_cali(void) {
  return prv_fetch_struct().vibe_cali;
}

void mfg_info_set_vibe_cali(uint8_t cali) {
  MfgData data = prv_fetch_struct();
  data.vibe_cali = cali;
  prv_update_struct(&data);
}

uint32_t mfg_info_get_rtc_freq(void) {
  return 0U;
}

void mfg_info_set_rtc_freq(uint32_t rtc_freq) {
  (void)rtc_freq;
}

void mfg_info_update_constant_data(void) {
}
