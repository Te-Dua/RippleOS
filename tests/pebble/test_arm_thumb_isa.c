/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! The Thumb decoder against a real ARM core.
//!
//! Each vector is a machine state and a code fragment that unicorn already ran on an ARM core;
//! this replays it through our interpreter and diffs every register, the flags and guest memory.
//! Both sides run until the program counter reaches the landing pad the fragment returns to, so
//! a jump table that picks the wrong case arrives there having computed the wrong thing rather
//! than at a different address -- which is how the TBB bug hid through a clean sweep.
//!
//! Regenerate with tools/arm_isa_vectors.py when the fragments or the app fixtures change.

#include "process_management/arm_thumb_isa.h"

#include "fixtures/arm_isa/arm_isa_vectors.auto.h"

#include "clar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

///////////////////////////////////////////////////////////
// Stubs

#include "stubs_logging.h"
#include "stubs_memory_layout.h"
#include "stubs_passert.h"
#include "stubs_serial.h"

///////////////////////////////////////////////////////////

#define DATA_OFFSET ARM_ISA_VEC_CODE_BYTES
#define DATA_BYTES (ARM_ISA_VEC_IMAGE_BYTES - ARM_ISA_VEC_CODE_BYTES)
#define MAX_STEPS 64

static uint8_t *s_image;

void test_arm_thumb_isa__initialize(void) {
  s_image = malloc(ARM_ISA_VEC_IMAGE_BYTES);
  cl_assert(s_image != NULL);
}

void test_arm_thumb_isa__cleanup(void) {
  free(s_image);
  s_image = NULL;
}

//! The same fill the generator seeded the data region with.
static void prv_reset_image(const ArmIsaVector *v) {
  memset(s_image, 0, ARM_ISA_VEC_IMAGE_BYTES);
  memcpy(s_image, v->code, v->code_len);
  for (uint32_t i = 0; i < DATA_BYTES; ++i) {
    s_image[DATA_OFFSET + i] = (uint8_t)((i * 31 + 7) & 0xFF);
  }
}

static uint32_t prv_crc32(const uint8_t *buf, uint32_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (uint32_t i = 0; i < len; ++i) {
    crc ^= buf[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
  }
  return ~crc;
}

//! Run one vector. Returns the number of disagreements, having printed each.
static int prv_check(const ArmIsaVector *v) {
  prv_reset_image(v);

  ArmCpu cpu = {
      .image = s_image,
      .image_base = ARM_ISA_VEC_BASE,
      .image_bytes = ARM_ISA_VEC_IMAGE_BYTES,
      /* The whole image is executable, matching the flat map the vectors were recorded against.
       * Refusing a branch into data is the bridge's policy, not the instruction set's, and it is
       * what arm_thumb_interp.c sets code_bytes for. */
      .code_bytes = ARM_ISA_VEC_IMAGE_BYTES,
      .stop = ARM_INTERP_LIMIT,
  };
  memcpy(cpu.r, v->in_r, sizeof(v->in_r));
  cpu.r[ARM_SP] = ARM_ISA_VEC_BASE + ARM_ISA_VEC_STACK;
  cpu.r[ARM_LR] = ARM_ISA_VEC_BASE + ARM_ISA_VEC_SENTINEL + 1;
  cpu.r[ARM_PC] = ARM_ISA_VEC_BASE;
  cpu.cpsr = v->in_nzcv;

  /* A fragment that returns is run to the landing pad; one that branches away -- which is most
   * of the control flow in an app -- is run for the instruction count the generator used, and
   * where the program counter went becomes part of the comparison. */
  const uint32_t landing = v->steps ? v->out_pc : (ARM_ISA_VEC_BASE + ARM_ISA_VEC_SENTINEL);
  const uint32_t budget = v->steps ? v->steps : MAX_STEPS;
  uint32_t steps = 0;
  while (steps < budget && cpu.stop == ARM_INTERP_LIMIT) {
    if (!v->steps && cpu.r[ARM_PC] == landing) {
      break;
    }
    arm_isa_step(&cpu);
    steps++;
  }

  int bad = 0;
  if (cpu.r[ARM_PC] != landing) {
    printf("%s (%s): stopped at pc=0x%08x after %u steps as %s, ARM says pc=0x%08x", v->name,
           v->disasm, cpu.r[ARM_PC], steps, arm_interp_stop_str(cpu.stop), landing);
    if (cpu.stop == ARM_INTERP_UNDEF) {
      printf(" (undef 0x%04x 0x%04x)", cpu.undef_insn, cpu.undef_insn2);
    } else if (cpu.stop == ARM_INTERP_FAULT) {
      printf(" (refused 0x%08x at arm_thumb_isa.c:%u)", cpu.fault_addr, cpu.fault_line);
    }
    printf("\n");
    return 1;
  }

  for (int i = 0; i < 13; ++i) {
    if (cpu.r[i] != v->out_r[i]) {
      printf("%s (%s): r%d = 0x%08x, ARM says 0x%08x\n", v->name, v->disasm, i, cpu.r[i],
             v->out_r[i]);
      bad++;
    }
  }
  if (cpu.r[ARM_SP] != v->out_r[13]) {
    printf("%s (%s): sp = 0x%08x, ARM says 0x%08x\n", v->name, v->disasm, cpu.r[ARM_SP],
           v->out_r[13]);
    bad++;
  }
  if (cpu.r[ARM_LR] != v->out_r[14]) {
    printf("%s (%s): lr = 0x%08x, ARM says 0x%08x\n", v->name, v->disasm, cpu.r[ARM_LR],
           v->out_r[14]);
    bad++;
  }
  if ((cpu.cpsr & 0xF0000000u) != v->out_nzcv) {
    printf("%s (%s): NZCV = 0x%x, ARM says 0x%x\n", v->name, v->disasm,
           (cpu.cpsr & 0xF0000000u) >> 28, v->out_nzcv >> 28);
    bad++;
  }
  const uint32_t crc = prv_crc32(s_image + DATA_OFFSET, DATA_BYTES);
  if (crc != v->out_mem_crc) {
    printf("%s (%s): guest memory crc 0x%08x, ARM says 0x%08x\n", v->name, v->disasm, crc,
           v->out_mem_crc);
    bad++;
  }
  return bad;
}

//! The fragments written by hand, each pinning a semantic a real app depended on.
void test_arm_thumb_isa__named_fragments(void) {
  int bad = 0, run = 0;
  for (size_t i = 0; i < sizeof(s_arm_isa_vectors) / sizeof(s_arm_isa_vectors[0]); ++i) {
    const ArmIsaVector *v = &s_arm_isa_vectors[i];
    if (!v->named) {
      continue;  // a harvested encoding, covered by the sweep below
    }
    run++;
    bad += prv_check(v);
  }
  cl_assert(run > 0);
  cl_assert_equal_i(bad, 0);
}

//! Every distinct encoding in the app fixtures, from random machine states.
void test_arm_thumb_isa__app_encodings(void) {
  int bad = 0;
  for (size_t i = 0; i < sizeof(s_arm_isa_vectors) / sizeof(s_arm_isa_vectors[0]); ++i) {
    bad += prv_check(&s_arm_isa_vectors[i]);
  }
  cl_assert_equal_i(bad, 0);
}
