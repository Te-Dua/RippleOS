/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <board/board.h>

#include <stdint.h>

#define GPIO_OUT_REG        (*(volatile uint32_t *)0x60004004)
#define GPIO_OUT_W1TS_REG   (*(volatile uint32_t *)0x60004008)
#define GPIO_OUT_W1TC_REG   (*(volatile uint32_t *)0x6000400C)
#define GPIO_ENABLE_REG     (*(volatile uint32_t *)0x60004020)
#define GPIO_ENABLE_W1TS    (*(volatile uint32_t *)0x60004024)
#define GPIO_ENABLE_W1TC    (*(volatile uint32_t *)0x60004028)
#define GPIO_IN_REG         (*(volatile uint32_t *)0x6000403C)

/* IO_MUX base: one register per GPIO, stride 4 */
#define IO_MUX_BASE         0x60009000
#define IO_MUX_REG(n)       (*(volatile uint32_t *)(IO_MUX_BASE + 4 + (n) * 4))
#define IO_MUX_MCU_SEL_S    12
#define IO_MUX_MCU_SEL_MASK (0x7u << IO_MUX_MCU_SEL_S)
#define IO_MUX_MCU_SEL_GPIO (1u << IO_MUX_MCU_SEL_S)  /* Function 1 = GPIO */
#define IO_MUX_FUN_IE       (1u << 9)                  /* Input enable */

/* GPIO_FUNCn_OUT_SEL_CFG — set to 0x80 for GPIO matrix output */
#define GPIO_FUNC_OUT_SEL_BASE 0x60004554
#define GPIO_FUNC_OUT_SEL(n) (*(volatile uint32_t *)(GPIO_FUNC_OUT_SEL_BASE + (n) * 4))

void gpio_output_init(const OutputConfig *pin_config, GPIOOType_TypeDef otype) {
  uint8_t pin = pin_config->gpio_pin;

  /* Select GPIO function in IO_MUX */
  uint32_t mux = IO_MUX_REG(pin);
  mux &= ~IO_MUX_MCU_SEL_MASK;
  mux |= IO_MUX_MCU_SEL_GPIO;
  IO_MUX_REG(pin) = mux;

  /* Route simple GPIO output through the matrix */
  GPIO_FUNC_OUT_SEL(pin) = 0x80;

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
  /* Just init as input — pull is handled by EXTI/IO_MUX if needed */
  gpio_input_init(input_cfg);
}

bool gpio_input_read(const InputConfig *input_cfg) {
  return (GPIO_IN_REG >> input_cfg->gpio_pin) & 1;
}
