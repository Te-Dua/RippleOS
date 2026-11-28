/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Brightness on an AMOLED panel. There is no backlight to drive: the pixels
 * emit, and the CO5300 dims them itself through DCS 0x51, so this is a one-byte
 * command rather than the C3's LEDC timer and duty register.
 *
 * That removes a whole class of problem the C3 has. There, GPIO3 appears to
 * drive the enable pin of a constant-current LED driver, so partial duty is
 * not partial light -- 50% is barely visible in a lit room -- and the BLE blob
 * can steal the LEDC peripheral's clock out from under the driver. Neither
 * applies here, and the panel's own dimming is monotonic.
 */

#include <pbl/drivers/backlight.h>
#include <pbl/drivers/backlight/co5300.h>

#include <stdint.h>

/* Brightness shares the panel's QSPI link, so the display driver owns it. */
#include <pbl/drivers/display/co5300.h>

/* DCS 0x51 takes 0..255. The service hands out 0..100. */
static uint8_t prv_scale(uint8_t percent) {
  if (percent >= PBL_BACKLIGHT_BRIGHTNESS_MAX) {
    return 255u;
  }
  return (uint8_t)((percent * 255u) / PBL_BACKLIGHT_BRIGHTNESS_MAX);
}

static int prv_init(const struct pbl_backlight *bl) {
  co5300_set_brightness(0);
  return 0;
}

static int prv_set_brightness(const struct pbl_backlight *bl, uint8_t brightness) {
  co5300_set_brightness(prv_scale(brightness));
  return 0;
}

static int prv_refresh(const struct pbl_backlight *bl) {
  if (bl->state->brightness != 0u) {
    co5300_set_brightness(prv_scale(bl->state->brightness));
  }
  return 0;
}

/* Continuous control: 0..100 maps into eight bits, so no two inputs collapse
 * onto the same output, and the default level mapping applies. */
static const struct pbl_backlight_ops s_ops = {
  .init = prv_init,
  .set_brightness = prv_set_brightness,
  .refresh = prv_refresh,
};

PBL_BACKLIGHT_STATE_DEFINE(pbl_backlight_co5300);
const struct pbl_backlight pbl_backlight_co5300 =
    PBL_BACKLIGHT_INIT(pbl_backlight_co5300, "backlight", nullptr, &s_ops);
PBL_DEVICE_REGISTER(pbl_backlight_co5300, &pbl_backlight_co5300.dev);
