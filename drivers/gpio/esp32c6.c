/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Ported from drivers/gpio/esp32c3.c. The register layout is the same IP; only
 * the block's base address moves, so the offsets are spelled out here against
 * the base from esp32c6_regs.h rather than being baked into absolute
 * constants the way the C3 driver has them.
 *
 * TODO: the offsets and field positions below are the C3's and are expected to
 * hold on the C6, but they have not been read off the C6 TRM. Confirm
 * GPIO_FUNC_OUT_SEL_CFG's base offset in particular -- it sits past the
 * per-pin arrays and is the one most likely to have moved.
 */

#include <board/board.h>

#include <stdint.h>

#include "esp32c6_regs.h"

#define GPIO_OUT_REG        ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0004)
#define GPIO_OUT_W1TS_REG   ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0008)
#define GPIO_OUT_W1TC_REG   ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x000C)
#define GPIO_ENABLE_REG     ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0020)
#define GPIO_ENABLE_W1TS    ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0024)
#define GPIO_ENABLE_W1TC    ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0028)
#define GPIO_IN_REG         ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x003C)

/* GPIO_FUNCn_OUT_SEL_CFG -- 0x80 selects plain GPIO matrix output */
#define GPIO_FUNC_OUT_SEL(n) ESP32C6_REG32(ESP32C6_GPIO_BASE + 0x0554 + (n) * 4)
#define GPIO_FUNC_OUT_SEL_GPIO 0x80

/* IO_MUX: one register per GPIO, stride 4, starting one word in */
#define IO_MUX_REG(n)       ESP32C6_REG32(ESP32C6_IO_MUX_BASE + 4 + (n) * 4)
#define IO_MUX_MCU_SEL_S    12
#define IO_MUX_MCU_SEL_MASK (0x7u << IO_MUX_MCU_SEL_S)
#define IO_MUX_MCU_SEL_GPIO (1u << IO_MUX_MCU_SEL_S)  /* Function 1 = GPIO */
#define IO_MUX_FUN_IE       (1u << 9)                  /* Input enable */
#define IO_MUX_FUN_WPU      (1u << 8)                  /* Pull-up enable */
#define IO_MUX_FUN_WPD      (1u << 7)                  /* Pull-down enable */

void gpio_output_init(const OutputConfig *pin_config, GPIOOType_TypeDef otype) {
  uint8_t pin = pin_config->gpio_pin;

  /* Select GPIO function in IO_MUX */
  uint32_t mux = IO_MUX_REG(pin);
  mux &= ~IO_MUX_MCU_SEL_MASK;
  mux |= IO_MUX_MCU_SEL_GPIO;
  IO_MUX_REG(pin) = mux;

  /* Route simple GPIO output through the matrix */
  GPIO_FUNC_OUT_SEL(pin) = GPIO_FUNC_OUT_SEL_GPIO;

  /* Enable output */
  GPIO_ENABLE_W1TS = (1u << pin);
}

void gpio_output_set(const OutputConfig *pin_config, bool asserted) {
  if (!pin_config->active_high) {
    asserted = !asserted;
  }
  if (asserted) {
    GPIO_OUT_W1TS_REG = (1u << pin_config->gpio_pin);
  } else {
    GPIO_OUT_W1TC_REG = (1u << pin_config->gpio_pin);
  }
}

void gpio_input_init(const InputConfig *input_cfg) {
  uint8_t pin = input_cfg->gpio_pin;

  /* Select GPIO function and enable input */
  uint32_t mux = IO_MUX_REG(pin);
  mux &= ~IO_MUX_MCU_SEL_MASK;
  mux |= IO_MUX_MCU_SEL_GPIO | IO_MUX_FUN_IE;
  IO_MUX_REG(pin) = mux;

  /* Disable output */
  GPIO_ENABLE_W1TC = (1u << pin);
}

void gpio_input_init_pull_up_down(const InputConfig *input_cfg, GPIOPuPd_TypeDef pupd) {
  gpio_input_init(input_cfg);

  /* The C3 driver ignored pupd and left the pull to EXTI/IO_MUX. This board
   * needs it: the PWR and BOOT buttons are the only two physical inputs and
   * both read through IO_MUX's own pulls. */
  uint32_t mux = IO_MUX_REG(input_cfg->gpio_pin);
  mux &= ~(IO_MUX_FUN_WPU | IO_MUX_FUN_WPD);
  if (pupd == GPIO_PuPd_UP) {
    mux |= IO_MUX_FUN_WPU;
  } else if (pupd == GPIO_PuPd_DOWN) {
    mux |= IO_MUX_FUN_WPD;
  }
  IO_MUX_REG(input_cfg->gpio_pin) = mux;
}

bool gpio_input_read(const InputConfig *input_cfg) {
  return (GPIO_IN_REG >> input_cfg->gpio_pin) & 1;
}
