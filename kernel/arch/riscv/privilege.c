/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/* RISC-V privilege stubs — everything runs in M-mode on QEMU */

#include <stdbool.h>

void mcu_state_set_thread_privilege(bool privilege) {
  (void)privilege;
}

bool mcu_state_is_privileged(void) {
  return true;
}
