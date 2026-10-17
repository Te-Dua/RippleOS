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

#include <stdint.h>

/* Implemented in drivers/display/co5300_esp32c6.c: brightness shares the
 * panel's QSPI link, so there is one owner of that peripheral, not two. */
void co5300_set_brightness(uint8_t brightness);

static uint8_t s_brightness;

/* DCS 0x51 takes 0..255. The service hands out 0..100. */
static uint8_t prv_scale(uint8_t percent) {
  if (percent >= 100u) {
    return 255u;
  }
  return (uint8_t)((percent * 255u) / 100u);
}

void backlight_init(void) {
  s_brightness = 0;
  co5300_set_brightness(0);
}

void backlight_set_brightness(uint8_t brightness) {
  s_brightness = brightness;
  co5300_set_brightness(prv_scale(brightness));
}

uint8_t backlight_get_level(uint8_t brightness) {
  /* Continuous control: 0..100 maps into eight bits, so no two inputs collapse
   * onto the same output. */
  return brightness;
}

void backlight_refresh(void) {
  if (s_brightness != 0u) {
    co5300_set_brightness(prv_scale(s_brightness));
  }
}
