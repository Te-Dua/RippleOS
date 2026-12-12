/* SPDX-FileCopyrightText: 2026 Te-Dua */
/* SPDX-License-Identifier: Apache-2.0 */

// RippleOS boot splash: a teal dot on ink navy sends rings out across the
// screen, and the wordmark fades in below it. Drawn straight into a frame
// buffer of the display's own format while the system comes up.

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

#define COLOR_INK  ARGB(0, 0, 1) // #0A1B33
#define COLOR_TEAL ARGB(0, 2, 2) // #1FD1C0
#define COLOR_MIST ARGB(3, 3, 3) // #F3F8F8

// A ring fades out as it grows: these are its colours, outermost last.
static const uint8_t s_ring_fade[] = {
  ARGB(0, 3, 3), ARGB(0, 2, 2), ARGB(0, 2, 2), ARGB(0, 1, 2), ARGB(0, 1, 2), ARGB(0, 1, 1),
};

#define FRAME_MS        50
#define FRAME_SLEEP_MS  25 // at least, every frame: this thread runs above the one booting
#define DOT_RADIUS      7
#define DOT_GROW_MS     200
#define RING_FIRST_MS   150
#define RING_PERIOD_MS  450
#define RING_WIDTH      3
#define RING_SPEED_X100 11 // pixels per 100 ms
#define WORD_FADE_MS    400
#define WORD_FADE_LEN   300
#define WORD_GAP        48 // from the ripple's centre to the top of the wordmark

static struct pbl_thread s_thread;
PBL_THREAD_STACK_DEFINE(s_stack, CONFIG_SERVICE_BOOT_SPLASH_THREAD_STACK_SIZE);
static struct pbl_thread *s_task;
static volatile bool s_running;
static struct pbl_display_buffer s_fb;
static uint64_t s_start_ms;

struct canvas {
  const struct pbl_display_buffer *fb;
  int16_t w, h;
  int16_t cx, cy; // ripple centre
  int16_t radius; // a ring's largest radius
};

static void prv_span(const struct canvas *c, int16_t y, int16_t x0, int16_t x1, uint8_t color) {
  if (y < 0 || y >= c->h) {
    return;
  }
  if (x0 < 0) {
    x0 = 0;
  }
  if (x1 >= c->w) {
    x1 = c->w - 1;
  }
  if (x0 > x1) {
    return;
  }
  memset(&c->fb->data[(uint32_t)y * c->fb->pitch + (uint32_t)x0], color, (size_t)(x1 - x0 + 1));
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

//! A filled annulus from inner (exclusive, 0 for a disc) to outer radius.
static void prv_annulus(const struct canvas *c, int16_t inner, int16_t outer, uint8_t color) {
  for (int16_t dy = -outer; dy <= outer; dy++) {
    const int16_t xo = prv_isqrt((int32_t)outer * outer - (int32_t)dy * dy);
    const int16_t y = c->cy + dy;
    if (inner > 0 && dy > -inner && dy < inner) {
      const int16_t xi = prv_isqrt((int32_t)inner * inner - (int32_t)dy * dy);
      prv_span(c, y, c->cx - xo, c->cx - xi, color);
      prv_span(c, y, c->cx + xi, c->cx + xo, color);
    } else {
      prv_span(c, y, c->cx - xo, c->cx + xo, color);
    }
  }
}

//! A channel of an ARGB2222 colour mixed towards another, level of 3 parts.
static uint8_t prv_mix(uint8_t bg, uint8_t fg, uint8_t level) {
  uint8_t out = 0xC0U;
  for (uint8_t shift = 0; shift <= 4; shift += 2) {
    const uint8_t b = (bg >> shift) & 3U;
    const uint8_t f = (fg >> shift) & 3U;
    out |= (uint8_t)(((b * (3U - level) + f * level + 1U) / 3U) << shift);
  }
  return out;
}

//! The wordmark at strength 0 (hidden) to 3 (full).
static void prv_wordmark(const struct canvas *c, uint8_t strength) {
  if (strength == 0) {
    return;
  }
  const int16_t x0 = (c->w - RIPPLE_WORDMARK_WIDTH) / 2;
  const int16_t y0 = c->cy + WORD_GAP;
  for (int16_t y = 0; y < RIPPLE_WORDMARK_HEIGHT; y++) {
    if (y0 + y < 0 || y0 + y >= c->h) {
      continue;
    }
    uint8_t *row = &c->fb->data[(uint32_t)(y0 + y) * c->fb->pitch];
    const uint8_t *src = &s_ripple_wordmark[y * RIPPLE_WORDMARK_WIDTH];
    for (int16_t x = 0; x < RIPPLE_WORDMARK_WIDTH; x++) {
      const uint8_t cover = (uint8_t)(((src[x] & 3U) * strength + 2U) / 3U);
      if (cover == 0 || x0 + x < 0 || x0 + x >= c->w) {
        continue;
      }
      const uint8_t fg = (src[x] & 0x80U) ? COLOR_TEAL : COLOR_MIST;
      row[x0 + x] = prv_mix(row[x0 + x], fg, cover);
    }
  }
}

//! The brand mark at rest: the dot with two soft halos.
static void prv_mark(const struct canvas *c) {
  prv_annulus(c, DOT_RADIUS + 4, DOT_RADIUS + 9, ARGB(0, 1, 1));
  prv_annulus(c, DOT_RADIUS, DOT_RADIUS + 4, ARGB(0, 1, 2));
  prv_annulus(c, 0, DOT_RADIUS, COLOR_TEAL);
}

static void prv_frame(const struct canvas *c, uint32_t t) {
  memset(c->fb->data, COLOR_INK, (size_t)c->fb->pitch * (size_t)c->h);

  // Rings, oldest first so newer ones paint over where they cross
  if (t >= RING_FIRST_MS) {
    const uint32_t since = t - RING_FIRST_MS;
    const uint32_t life_ms = ((uint32_t)c->radius * 100U) / RING_SPEED_X100;
    const uint32_t newest = since / RING_PERIOD_MS;
    const uint32_t oldest = (since > life_ms) ? (since - life_ms) / RING_PERIOD_MS : 0;
    for (uint32_t i = oldest; i <= newest; i++) {
      const uint32_t age = since - i * RING_PERIOD_MS;
      const int16_t r = (int16_t)(DOT_RADIUS + (age * RING_SPEED_X100) / 100U);
      if (r > c->radius) {
        continue;
      }
      const uint32_t step = ((uint32_t)r * sizeof(s_ring_fade)) / ((uint32_t)c->radius + 1U);
      prv_annulus(c, r, r + RING_WIDTH, s_ring_fade[step]);
    }
  }

  // The dot grows in, then rests with its halos
  if (t < DOT_GROW_MS) {
    prv_annulus(c, 0, (int16_t)(1 + (DOT_RADIUS * t) / DOT_GROW_MS), COLOR_TEAL);
  } else {
    prv_mark(c);
  }

  uint8_t strength = 0;
  if (t >= WORD_FADE_MS + WORD_FADE_LEN) {
    strength = 3;
  } else if (t >= WORD_FADE_MS) {
    strength = (uint8_t)(1U + ((t - WORD_FADE_MS) * 3U) / WORD_FADE_LEN);
  }
  prv_wordmark(c, strength);
}

static void prv_canvas(struct canvas *c, const struct pbl_display_buffer *fb) {
  const struct pbl_display_props *props = pbl_display_get_props(DISPLAY);

  c->fb = fb;
  c->w = (int16_t)props->width;
  c->h = (int16_t)props->height;
  c->cx = c->w / 2;
  // The dot and the wordmark together are centred; the rings run on past the screen's edge
  c->cy = (c->h - (WORD_GAP + RIPPLE_WORDMARK_HEIGHT)) / 2 + DOT_RADIUS;
  c->radius = c->w / 2 + 20;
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
