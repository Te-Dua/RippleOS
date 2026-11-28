/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

/**
 * Round mask of the 240x240 GC9A01 panel on the ESP32-C3 board: each entry is a
 * top-half row's inset from the left edge, mirrored for the right and the
 * bottom half. Generated with radius 120, centre 119.5:
 * inset = 120 if the row misses the circle, else ceil(centre - sqrt(r^2 - dy^2)).
 */
static const uint8_t pbl_panel_gc9a01_esp32c3_round_mask[] = {
  109, 101,  96,  91,  87,  84,  81,  78,  76,  73,  71,  69,  67,  65,  63,  61,  59,  58,  56,  54,
   53,  51,  50,  49,  47,  46,  45,  44,  42,  41,  40,  39,  38,  37,  36,  35,  34,  33,  32,  31,
   30,  29,  28,  28,  27,  26,  25,  24,  24,  23,  22,  21,  21,  20,  19,  19,  18,  18,  17,  16,
   16,  15,  15,  14,  14,  13,  13,  12,  12,  11,  11,  10,  10,   9,   9,   9,   8,   8,   7,   7,
    7,   6,   6,   6,   5,   5,   5,   4,   4,   4,   4,   3,   3,   3,   3,   3,   2,   2,   2,   2,
    2,   1,   1,   1,   1,   1,   1,   1,   1,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
};
