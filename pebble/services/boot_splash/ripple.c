/* SPDX-FileCopyrightText: 2026 Te-Dua */
/* SPDX-License-Identifier: Apache-2.0 */

// RippleOS boot splash, drawn like a Pebble of old: everything is set on a grid of
// double-sized pixels, fades are ordered dithers rather than blends, and a bar runs
// back and forth under the logo while the system comes up. A teal dot sends rings
// out across the screen and the wordmark dissolves in below it.

#include "ripple_wordmark.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <pbl/drivers/backlight.h>
#include <pbl/drivers/display.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/malloc.h>
#include <pbl/kernel/thread.h>
#include <pbl/kernel/time.h>
#include <pbl/services/boot_splash.h>

// ARGB2222 colours: two bits per channel, alpha always set.
#define ARGB(r, g, b) ((uint8_t)(0xC0U | ((r) << 4) | ((g) << 2) | (b)))

#define COLOR_INK    ARGB(0, 0, 1) // #0A1B33
#define COLOR_DEEP   ARGB(0, 1, 1) // #0E7F76
#define COLOR_TEAL   ARGB(0, 2, 2) // #1FD1C0
#define COLOR_BRIGHT ARGB(0, 3, 3)
#define COLOR_MIST   ARGB(3, 3, 3) // #F3F8F8

// A ring fades through these as it grows, dithered from one to the next.
static const uint8_t s_ring_ramp[] = {COLOR_BRIGHT, COLOR_TEAL, COLOR_DEEP, COLOR_INK};

// 4x4 ordered dither thresholds, 0 to 15.
static const uint8_t s_bayer[4][4] = {
  {0, 8, 2, 10},
  {12, 4, 14, 6},
  {3, 11, 1, 9},
  {15, 7, 13, 5},
};

#define PX              2 // screen pixels per splash pixel, each way
#define FRAME_MS        50
#define FRAME_SLEEP_MS  25 // at least, every frame: this thread runs above the one booting
#define DOT_RADIUS      4
#define DOT_GROW_MS     200
#define RING_FIRST_MS   150
#define RING_PERIOD_MS  500
#define RING_SPEED_X100 4 // splash pixels per 100 ms
#define WORD_FADE_MS    400
#define WORD_FADE_LEN   400
#define WORD_GAP        16 // from the ripple's centre to the top of the wordmark
#define BAR_GAP         8  // from the wordmark to the bar
#define BAR_WIDTH       41 // odd, like the dot and the wordmark, so all three share a centre
#define BAR_HEIGHT      2
#define BAR_KNOB        11
#define BAR_PERIOD_MS   2000

static struct pbl_thread s_thread;
PBL_THREAD_STACK_DEFINE(s_stack, CONFIG_SERVICE_BOOT_SPLASH_THREAD_STACK_SIZE);
static struct pbl_thread *s_task;
static volatile bool s_running;
static struct pbl_display_buffer s_fb;
static uint64_t s_start_ms;

struct canvas {
  const struct pbl_display_buffer *fb;
  int16_t w, h;   // in splash pixels
  int16_t fb_h;   // in screen pixels
  int16_t cx, cy; // ripple centre
  int16_t radius; // a ring's largest radius
};

static void prv_px(const struct canvas *c, int16_t x, int16_t y, uint8_t color) {
  if (x < 0 || x >= c->w || y < 0 || y >= c->h) {
    return;
  }
  uint8_t *p = &c->fb->data[(uint32_t)y * PX * c->fb->pitch + (uint32_t)x * PX];
  for (int i = 0; i < PX; i++, p += c->fb->pitch) {
    memset(p, color, PX);
  }
}

//! A run of pixels, each one ramp[idx] or, where the dither says so, ramp[idx + 1].
static void prv_span(const struct canvas *c, int16_t y, int16_t x0, int16_t x1, const uint8_t *ramp,
                     uint8_t level) {
  const uint8_t idx = level >> 4;
  const uint8_t frac = level & 15U;
  for (int16_t x = x0; x <= x1; x++) {
    const bool next = frac > s_bayer[y & 3][x & 3];
    prv_px(c, x, y, ramp[idx + (next ? 1 : 0)]);
  }
}

static int16_t prv_isqrt(int32_t v) {
  if (v <= 0) {
    return 0;
  }
  int32_t r = 0;
  int32_t bit = 1 << 30;
  while (bit > v) {
    bit >>= 2;
  }
  while (bit != 0) {
    if (v >= r + bit) {
      v -= r + bit;
      r = (r >> 1) + bit;
    } else {
      r >>= 1;
    }
    bit >>= 2;
  }
  return (int16_t)r;
}

//! A filled annulus from inner (exclusive, 0 for a disc) to outer radius, in whole pixels.
static void prv_annulus(const struct canvas *c, int16_t inner, int16_t outer, const uint8_t *ramp,
                        uint8_t level) {
  // Radii measured to pixel centres, plus a half, so small circles come out round
  const int32_t ro2 = (int32_t)outer * outer + outer;
  const int32_t ri2 = (int32_t)inner * inner + inner;
  for (int16_t dy = -outer; dy <= outer; dy++) {
    const int16_t y = c->cy + dy;
    const int16_t xo = prv_isqrt(ro2 - (int32_t)dy * dy);
    if (inner > 0 && (int32_t)dy * dy <= ri2) {
      const int16_t xi = prv_isqrt(ri2 - (int32_t)dy * dy) + 1;
      if (xi <= xo) {
        prv_span(c, y, c->cx - xo, c->cx - xi, ramp, level);
        prv_span(c, y, c->cx + xi, c->cx + xo, ramp, level);
      }
    } else {
      prv_span(c, y, c->cx - xo, c->cx + xo, ramp, level);
    }
  }
}

static void prv_disc(const struct canvas *c, int16_t radius, uint8_t color) {
  const uint8_t ramp[2] = {color, color};
  prv_annulus(c, 0, radius, ramp, 0);
}

//! The wordmark, dissolved in by the dither: level 0 hidden, 16 whole.
static void prv_wordmark(const struct canvas *c, uint8_t level) {
  const int16_t x0 = c->cx - RIPPLE_WORDMARK_WIDTH / 2;
  const int16_t y0 = c->cy + WORD_GAP;
  for (int16_t y = 0; y < RIPPLE_WORDMARK_HEIGHT; y++) {
    const uint8_t *src = &s_ripple_wordmark[y * RIPPLE_WORDMARK_WIDTH];
    for (int16_t x = 0; x < RIPPLE_WORDMARK_WIDTH; x++) {
      if ((src[x] & 3U) == 0 || level <= s_bayer[(y0 + y) & 3][(x0 + x) & 3]) {
        continue;
      }
      prv_px(c, x0 + x, y0 + y, (src[x] & 0x80U) ? COLOR_TEAL : COLOR_MIST);
    }
  }
}

//! The progress bar of the Pebble splash: a knob running back and forth along a track.
static void prv_bar(const struct canvas *c, uint32_t t) {
  const int16_t x0 = c->cx - BAR_WIDTH / 2;
  const int16_t y0 = c->cy + WORD_GAP + RIPPLE_WORDMARK_HEIGHT + BAR_GAP;
  const uint32_t phase = t % BAR_PERIOD_MS;
  const uint32_t half = BAR_PERIOD_MS / 2;
  const uint32_t travel = BAR_WIDTH - BAR_KNOB;
  const int16_t knob = (int16_t)((phase < half) ? (phase * travel) / half
                                                : travel - ((phase - half) * travel) / half);

  for (int16_t y = y0; y < y0 + BAR_HEIGHT; y++) {
    for (int16_t x = 0; x < BAR_WIDTH; x++) {
      const bool on = x >= knob && x < knob + BAR_KNOB;
      prv_px(c, x0 + x, y, on ? COLOR_TEAL : COLOR_DEEP);
    }
  }
}

static void prv_frame(const struct canvas *c, uint32_t t) {
  memset(c->fb->data, COLOR_INK, (size_t)c->fb->pitch * (size_t)c->fb_h);

  // Rings, oldest first so newer ones paint over where they cross
  if (t >= RING_FIRST_MS) {
    const uint32_t since = t - RING_FIRST_MS;
    const uint32_t life_ms = ((uint32_t)c->radius * 100U) / RING_SPEED_X100;
    const uint32_t newest = since / RING_PERIOD_MS;
    const uint32_t oldest = (since > life_ms) ? (since - life_ms) / RING_PERIOD_MS : 0;
    for (uint32_t i = oldest; i <= newest; i++) {
      const uint32_t age = since - i * RING_PERIOD_MS;
      const int16_t r = (int16_t)(DOT_RADIUS + 1 + (age * RING_SPEED_X100) / 100U);
      if (r > c->radius) {
        continue;
      }
      // Through the ramp from its first colour to ink as it reaches its largest radius
      const uint8_t level =
          (uint8_t)(((uint32_t)r * 16U * (sizeof(s_ring_ramp) - 1U)) / ((uint32_t)c->radius + 1U));
      prv_annulus(c, r - 1, r, s_ring_ramp, level);
    }
  }

  // The dot grows in a pixel at a time
  const int16_t dot =
      (t < DOT_GROW_MS) ? (int16_t)(1 + ((DOT_RADIUS - 1) * t) / DOT_GROW_MS) : DOT_RADIUS;
  prv_disc(c, dot, COLOR_TEAL);

  if (t >= WORD_FADE_MS) {
    const uint32_t in = t - WORD_FADE_MS;
    prv_wordmark(c, (in >= WORD_FADE_LEN) ? 16U : (uint8_t)((in * 16U) / WORD_FADE_LEN));
    prv_bar(c, in);
  }
}

static void prv_canvas(struct canvas *c, const struct pbl_display_buffer *fb) {
  const struct pbl_display_props *props = pbl_display_get_props(DISPLAY);

  c->fb = fb;
  c->w = (int16_t)(props->width / PX);
  c->h = (int16_t)(props->height / PX);
  c->fb_h = (int16_t)props->height;
  c->cx = c->w / 2;
  // The dot, the wordmark and the bar together are centred; the rings run on past the edge
  const int16_t group = DOT_RADIUS + WORD_GAP + RIPPLE_WORDMARK_HEIGHT + BAR_GAP + BAR_HEIGHT;
  c->cy = (c->h - group) / 2 + DOT_RADIUS;
  c->radius = c->w / 2 + 12;
}

static void prv_show(const struct pbl_display_buffer *fb) {
  const struct pbl_display_props *props = pbl_display_get_props(DISPLAY);

  (void)pbl_display_update_sync(DISPLAY, fb, 0U, props->height - 1U);
}

static void prv_task(void *param) {
  struct canvas c;
  prv_canvas(&c, &s_fb);

  while (s_running) {
    const uint64_t frame_start = pbl_uptime_ms();
    prv_frame(&c, (uint32_t)(frame_start - s_start_ms));
    prv_show(&s_fb);

    uint64_t next = frame_start + FRAME_MS;
    const uint64_t earliest = pbl_uptime_ms() + FRAME_SLEEP_MS;
    if (next < earliest) {
      next = earliest;
    }
    while (s_running && pbl_uptime_ms() < next) {
      pbl_thread_sleep(PBL_MSEC(5));
    }
  }

  s_task = nullptr;
  pbl_thread_abort(nullptr);
}

void boot_splash_start(void) {
  const struct pbl_display_props *props;

  if (pbl_device_init(&DISPLAY->dev) != 0) {
    return;
  }
  props = pbl_display_get_props(DISPLAY);
  if (props->format != PBL_DISPLAY_FORMAT_ARGB2222) {
    return;
  }

  s_fb = (struct pbl_display_buffer){
    .data = pbl_malloc((size_t)props->width * props->height),
    .pitch = props->width,
  };
  if (s_fb.data == nullptr) {
    return;
  }

  // The backlight is dark after its init, and a dark AMOLED panel sleeps and drops frames
  (void)pbl_backlight_set_brightness(BACKLIGHT, PBL_BACKLIGHT_BRIGHTNESS_MAX);

  s_start_ms = pbl_uptime_ms();
  s_running = true;
  struct pbl_thread_attr attr = {
    .name = "BootSplash",
    .entry = prv_task,
    .prio = CONFIG_SERVICE_BOOT_SPLASH_THREAD_PRIO,
    .privileged = true,
    .stack = s_stack,
    .stack_size = sizeof(s_stack),
  };
  if (pbl_thread_create(&s_thread, &attr) == 0) {
    s_task = &s_thread;
  } else {
    s_running = false;
    (void)pbl_backlight_set_brightness(BACKLIGHT, 0);
    pbl_free(s_fb.data);
    s_fb.data = nullptr;
  }
}

void boot_splash_stop(void) {
  if (s_fb.data == nullptr) {
    return;
  }

  // Let the animation play for at least its minimum time, so a fast boot does not cut it short
  while (s_task != nullptr &&
         pbl_uptime_ms() - s_start_ms < (uint64_t)CONFIG_SERVICE_BOOT_SPLASH_MIN_MS) {
    pbl_sleep_ms(10);
  }

  s_running = false;
  while (s_task != nullptr) {
    pbl_sleep_ms(10);
  }

  // Dark again, as the light service expects to find it
  (void)pbl_backlight_set_brightness(BACKLIGHT, 0);

  pbl_free(s_fb.data);
  s_fb.data = nullptr;
}
