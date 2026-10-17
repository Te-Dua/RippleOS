/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! The ARM Thumb-2 instruction set, with no firmware in it.
//!
//! Split out of arm_thumb_interp.c so that it can be built for the host and run against a real
//! ARM core. Every interpreter bug found so far was found that way rather than by reading the
//! architecture manual, and a decoder that only exists inside the firmware cannot be swept.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ARM_SP 13
#define ARM_LR 14
#define ARM_PC 15

#define CPSR_N (1u << 31)
#define CPSR_Z (1u << 30)
#define CPSR_C (1u << 29)
#define CPSR_V (1u << 28)

//! Guest stack, at the top of the image.
#define ARM_INTERP_GUEST_STACK 4096

typedef enum {
  ARM_INTERP_OS_CALL = 0,
  ARM_INTERP_SVC,
  ARM_INTERP_EXIT,
  ARM_INTERP_UNDEF,
  ARM_INTERP_FAULT,
  ARM_INTERP_LIMIT,
} ArmInterpStop;

typedef struct {
  ArmInterpStop stop;
  uint32_t r[16];
  uint32_t cpsr;
  uint32_t os_target;
  uint32_t steps;
  uint32_t os_calls;
  uint16_t undef_insn;
  uint16_t undef_insn2;
} ArmInterpResult;

#define ARM_SP 13
#define ARM_LR 14
#define ARM_PC 15

#define CPSR_N (1u << 31)
#define CPSR_Z (1u << 30)
#define CPSR_C (1u << 29)
#define CPSR_V (1u << 28)

typedef struct {
  uint32_t r[16];
  uint32_t cpsr;
  uint8_t *image;
  uint32_t image_base;
  uint32_t image_bytes;
  uint32_t code_bytes;
  ArmInterpStop stop;
  uint32_t os_target;
  uint16_t undef_insn;
  uint16_t undef_insn2;
  uint8_t it_state;
  //! Address the refused access was for. Meaningless unless fault_line names a memory check.
  uint32_t fault_addr;
  //! Source line of the check that stopped the guest. Every fault site looks identical from
  //! outside -- a branch into data, an unreadable instruction and a refused load all arrive as
  //! ARM_INTERP_FAULT -- and which one it was is the whole diagnosis.
  uint16_t fault_line;
} ArmCpu;

//! Storage for the hidden pointer an ARM caller passes for a struct return. Lives here because
//! the guest may read it back through the ordinary memory checks.
extern uint32_t arm_isa_ret8_hidden[2];

//! Execute one instruction, or one IT block's worth of condition state.
void arm_isa_step(ArmCpu *cpu);

//! Is [addr, addr+need) inside the guest's code, or its whole map?
bool arm_isa_in_code(const ArmCpu *cpu, uint32_t addr, uint32_t need);
bool arm_isa_in_mem(const ArmCpu *cpu, uint32_t addr, uint32_t need);

//! Write to guest memory, honouring the same checks the guest's own stores go through.
bool arm_isa_copy_to(ArmCpu *cpu, uint32_t addr, const void *in, uint32_t n);

const char *arm_interp_stop_str(ArmInterpStop stop);
