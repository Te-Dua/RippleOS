/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pebble.h>

static TextLayer *s_time_layer;
static char s_time_text[16];

static void prv_update_time(void) {
  clock_copy_time_string(s_time_text, sizeof(s_time_text));
  text_layer_set_text(s_time_layer, s_time_text);
}

static void prv_tick(struct tm *tick_time, TimeUnits units_changed) {
  (void)tick_time;
  (void)units_changed;
  prv_update_time();
}

int main(void) {
  Window *window = window_create();
  window_set_background_color(window, GColorWhite);
  s_time_layer = text_layer_create(GRect(0, 60, 144, 48));
  text_layer_set_background_color(s_time_layer, GColorWhite);
  text_layer_set_text_color(s_time_layer, GColorBlack);
  text_layer_set_text_alignment(s_time_layer, GTextAlignmentCenter);
  text_layer_set_font(s_time_layer, fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD));
  layer_add_child(window_get_root_layer(window), text_layer_get_layer(s_time_layer));
  prv_update_time();
  window_stack_push(window, true);
  tick_timer_service_subscribe(MINUTE_UNIT, prv_tick);
  app_event_loop();
}
