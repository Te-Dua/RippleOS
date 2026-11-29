/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C3 and ESP32-C6 hardware random number generator.
 *
 * Each read of the data register returns a fresh 32-bit word. The noise
 * source is true random while the radio runs, which it does whenever
 * Bluetooth is on; with the radio off it still mixes in the SAR ADC and the
 * fast RC oscillator's jitter.
 */

#include <stdint.h>

#include <pbl/drivers/rng.h>

#if defined(CONFIG_SOC_ESP32C3)
#define RNG_DATA_REG 0x600260B0u
#else
#define RNG_DATA_REG 0x600B2808u
#endif

int rng_rand(uint32_t *rand_out) {
  *rand_out = *(volatile const uint32_t *)RNG_DATA_REG;
  return 0;
}
