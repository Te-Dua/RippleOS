/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "arm_thumb_isa.h"

#include "console/dbgserial.h"
#include "process_management/process_regions.h"

#include <inttypes.h>
#include <string.h>

static bool prv_in_range(uint32_t addr, uint32_t size, uint32_t need) {
  return addr < size && (size - addr) >= need;
}

static bool prv_in_code(const ArmCpu *cpu, uint32_t addr, uint32_t need) {
  return prv_in_range(addr - cpu->image_base, cpu->code_bytes, need);
}

static bool prv_in_mem(const ArmCpu *cpu, uint32_t addr, uint32_t need) {
  return prv_in_range(addr - cpu->image_base, cpu->image_bytes, need);
}

static bool prv_in_app_ram(uint32_t addr, uint32_t need) {
  const struct pbl_mpu_region *region = process_region_app();
  return region && pbl_mpu_region_contains_buffer(region, (const void *)(uintptr_t)addr, need);
}

uint32_t arm_isa_ret8_hidden[2];

static bool prv_in_ret8_hidden(uint32_t addr, uint32_t n) {
  const uint32_t base = (uint32_t)(uintptr_t)arm_isa_ret8_hidden;
  return addr >= base && n <= sizeof(arm_isa_ret8_hidden) && (addr - base) + n <= sizeof(arm_isa_ret8_hidden);
}

static bool prv_copy_from(ArmCpu *cpu, uint32_t addr, void *out, uint32_t n) {
  if (prv_in_ret8_hidden(addr, n)) {
    memcpy(out, (const void *)(uintptr_t)addr, n);
    return true;
  }
  if (prv_in_mem(cpu, addr, n)) {
    memcpy(out, cpu->image + (addr - cpu->image_base), n);
    return true;
  }
  if (prv_in_app_ram(addr, n)) {
    memcpy(out, (const void *)(uintptr_t)addr, n);
    return true;
  }
  if (n == 4 && (addr & 3u) == 0) {
    memcpy(out, (const void *)(uintptr_t)addr, n);
    return true;
  }
  cpu->fault_addr = addr;
  return false;
}

static bool prv_copy_to(ArmCpu *cpu, uint32_t addr, const void *in, uint32_t n) {
  if (prv_in_ret8_hidden(addr, n)) {
    memcpy((void *)(uintptr_t)addr, in, n);
    return true;
  }
  if (prv_in_mem(cpu, addr, n)) {
    memcpy(cpu->image + (addr - cpu->image_base), in, n);
    return true;
  }
  if (prv_in_app_ram(addr, n)) {
    memcpy((void *)(uintptr_t)addr, in, n);
    return true;
  }
  cpu->fault_addr = addr;
  return false;
}

/* ARM AddWithCarry. Returns a + b + carry_in and, when set_flags is true,
 * writes all four condition flags. Subtraction is a + ~b + 1.
 *
 * Carry and overflow used to be left untouched here: only N and Z were ever
 * written. Unsigned conditions then read a stale carry, so the very common
 *
 *     sub  r1, r2, #'a'
 *     cmp  r1, #25
 *     bhi  skip          @ not a lowercase letter
 *     sub  r2, #32       @ uppercase it
 *
 * never took its branch and uppercased every byte, digits and punctuation
 * included. That is one instruction away from any unsigned bounds check, so
 * it affected far more than toupper. */
static uint32_t prv_add_with_carry(ArmCpu *cpu, uint32_t a, uint32_t b, uint32_t cin,
                                   bool set_flags) {
  const uint64_t usum = (uint64_t)a + (uint64_t)b + (uint64_t)cin;
  const uint32_t res = (uint32_t)usum;
  if (set_flags) {
    cpu->cpsr &= ~(CPSR_N | CPSR_Z | CPSR_C | CPSR_V);
    if (res == 0) {
      cpu->cpsr |= CPSR_Z;
    }
    if (res & 0x80000000u) {
      cpu->cpsr |= CPSR_N;
    }
    if (usum >> 32) {
      cpu->cpsr |= CPSR_C;
    }
    if ((~(a ^ b) & (a ^ res)) & 0x80000000u) {
      cpu->cpsr |= CPSR_V;
    }
  }
  return res;
}

static void prv_set_nz(ArmCpu *cpu, uint32_t val) {
  cpu->cpsr &= ~(CPSR_N | CPSR_Z);
  if (val == 0) {
    cpu->cpsr |= CPSR_Z;
  }
  if (val & 0x80000000u) {
    cpu->cpsr |= CPSR_N;
  }
}

static bool prv_read16(ArmCpu *cpu, uint32_t addr, uint16_t *out) {
  return prv_copy_from(cpu, addr, out, sizeof(*out));
}

static bool prv_read32(ArmCpu *cpu, uint32_t addr, uint32_t *out) {
  return prv_copy_from(cpu, addr, out, sizeof(*out));
}

static bool prv_write32(ArmCpu *cpu, uint32_t addr, uint32_t val) {
  return prv_copy_to(cpu, addr, &val, sizeof(val));
}

static bool prv_read8(ArmCpu *cpu, uint32_t addr, uint8_t *out) {
  return prv_copy_from(cpu, addr, out, sizeof(*out));
}

static bool prv_write8(ArmCpu *cpu, uint32_t addr, uint8_t val) {
  return prv_copy_to(cpu, addr, &val, sizeof(val));
}

static bool prv_write16(ArmCpu *cpu, uint32_t addr, uint16_t val) {
  return prv_copy_to(cpu, addr, &val, sizeof(val));
}

static uint32_t prv_ror32(uint32_t val, uint32_t rot);
static void prv_bx(ArmCpu *cpu, uint32_t dest);

//! Carry-out for a shift by a register amount, whose amount is the low byte and so may
//! reach or exceed 32 -- where the carry is the last bit shifted out, not a bit of the result.
static bool prv_shift_reg_carry(uint32_t val, uint32_t type, uint32_t amount, bool carry_in) {
  const uint32_t n = amount & 0xffu;
  if (n == 0) {
    return carry_in;
  }
  if (type == 2) {  // asr
    return (((int32_t)val >> ((n >= 32u) ? 31 : (int32_t)(n - 1u))) & 1) != 0;
  }
  if (n > 32u) {
    return false;
  }
  if (type == 0) {  // lsl
    return ((val >> (32u - n)) & 1u) != 0;
  }
  return ((val >> (n - 1u)) & 1u) != 0;  // lsr
}

//! Shift_C: the shifted value plus the carry it hands the logical data-processing
//! instructions. Soft-float carries its 64-bit intermediates across register pairs with
//! shift-and-adc chains, so a shift that drops its carry loses a whole bit of mantissa.
//! RRX is not optional either -- it is the only way the carry gets back into bit 31.
static uint32_t prv_shift_imm_c(uint32_t val, uint32_t type, uint32_t imm5, bool carry_in,
                                bool *carry_out) {
  *carry_out = carry_in;
  switch (type) {
    case 0:
      if (imm5 != 0) {
        *carry_out = ((val >> (32u - imm5)) & 1u) != 0;
        return val << imm5;
      }
      return val;
    case 1: {
      const uint32_t n = (imm5 == 0) ? 32u : imm5;
      *carry_out = ((val >> (n - 1u)) & 1u) != 0;
      return (n == 32u) ? 0u : (val >> n);
    }
    case 2: {
      const uint32_t n = (imm5 == 0) ? 32u : imm5;
      *carry_out = (((int32_t)val >> ((n >= 32u) ? 31 : (int32_t)(n - 1u))) & 1) != 0;
      return (uint32_t)((int32_t)val >> ((n >= 32u) ? 31 : (int32_t)n));
    }
    default: {
      if (imm5 == 0) {  // rrx
        *carry_out = (val & 1u) != 0;
        return (val >> 1) | ((uint32_t)carry_in << 31);
      }
      const uint32_t res = prv_ror32(val, imm5);
      *carry_out = ((res >> 31) & 1u) != 0;
      return res;
    }
  }
}

static bool prv_ldmdb(ArmCpu *cpu, uint32_t rn, uint16_t rlist, bool writeback) {
  uint32_t count = 0;
  for (int i = 0; i <= 15; ++i) {
    if (rlist & (1u << i)) {
      count++;
    }
  }
  if (count == 0) {
    return false;
  }
  uint32_t addr = cpu->r[rn] - 4u * count;
  const uint32_t start = addr;
  for (int i = 0; i <= 15; ++i) {
    if ((rlist & (1u << i)) == 0) {
      continue;
    }
    uint32_t val;
    if (!prv_read32(cpu, addr, &val)) {
      return false;
    }
    addr += 4;
    if (i == ARM_PC) {
      prv_bx(cpu, val);
    } else if (!(writeback && (uint32_t)i == rn)) {
      cpu->r[i] = val;
    }
  }
  if (writeback) {
    cpu->r[rn] = start;
  }
  return true;
}

static bool prv_stmdb(ArmCpu *cpu, uint32_t rn, uint16_t rlist, bool writeback) {
  uint32_t count = 0;
  for (int i = 0; i <= 15; ++i) {
    if (rlist & (1u << i)) {
      count++;
    }
  }
  if (count == 0) {
    return false;
  }
  uint32_t addr = cpu->r[rn] - 4u * count;
  const uint32_t start = addr;
  for (int i = 0; i <= 15; ++i) {
    if ((rlist & (1u << i)) == 0) {
      continue;
    }
    if (!prv_write32(cpu, addr, cpu->r[i])) {
      return false;
    }
    addr += 4;
  }
  if (writeback) {
    cpu->r[rn] = start;
  }
  return true;
}

static bool prv_push(ArmCpu *cpu, uint16_t rlist, bool push_lr) {
  uint32_t sp = cpu->r[ARM_SP];
  for (int i = 15; i >= 0; --i) {
    const bool take = (i == ARM_LR) ? push_lr : ((i < 8) && (rlist & (1u << i)));
    if (!take) {
      continue;
    }
    sp -= 4;
    if (!prv_write32(cpu, sp, cpu->r[i])) {
      return false;
    }
  }
  cpu->r[ARM_SP] = sp;
  return true;
}

static void prv_bx(ArmCpu *cpu, uint32_t dest) {
  const uint32_t dest_even = dest & ~1u;
  if (dest_even == 0) {
    cpu->stop = ARM_INTERP_EXIT;
    return;
  }
  if (prv_in_code(cpu, dest_even, 2)) {
    cpu->r[ARM_PC] = dest_even;
    return;
  }
  if (prv_in_mem(cpu, dest_even, 2)) {
    cpu->fault_line = (uint16_t)__LINE__;
    cpu->stop = ARM_INTERP_FAULT;
    return;
  }
  cpu->os_target = dest;
  cpu->stop = ARM_INTERP_OS_CALL;
}

static bool prv_ldmia(ArmCpu *cpu, uint32_t rn, uint16_t rlist, bool writeback) {
  uint32_t addr = cpu->r[rn];
  for (int i = 0; i <= 15; ++i) {
    if ((rlist & (1u << i)) == 0) {
      continue;
    }
    uint32_t val;
    if (!prv_read32(cpu, addr, &val)) {
      return false;
    }
    addr += 4;
    if (i == ARM_PC) {
      prv_bx(cpu, val);
    } else {
      cpu->r[i] = val;
    }
  }
  if (writeback && (rlist & (1u << rn)) == 0) {
    cpu->r[rn] = addr;
  }
  return true;
}

static bool prv_pop(ArmCpu *cpu, uint16_t rlist, bool pop_pc) {
  const uint16_t list = (uint16_t)((rlist & 0xffu) | (pop_pc ? (1u << ARM_PC) : 0));
  return prv_ldmia(cpu, ARM_SP, list, true);
}

static void prv_undef(ArmCpu *cpu, uint16_t insn, uint16_t insn2) {
  cpu->undef_insn = insn;
  cpu->undef_insn2 = insn2;
  cpu->stop = ARM_INTERP_UNDEF;
}

static bool prv_is_thumb32(uint16_t hw) {
  return ((hw & 0xe000) == 0xe000) && ((hw & 0x1800) != 0);
}

static uint32_t prv_ror32(uint32_t val, uint32_t rot) {
  rot &= 31u;
  if (rot == 0) {
    return val;
  }
  return (val >> rot) | (val << (32u - rot));
}

//! ThumbExpandImm_C. The rotated form hands the logical instructions their carry, so an
//! `orrs.w rd, rn, #0x...` decides the carry an `adc` after it consumes.
static uint32_t prv_thumb_expand_imm_c(uint32_t imm12, bool carry_in, bool *carry_out);

static uint32_t prv_thumb_expand_imm(uint32_t imm12) {
  if (((imm12 >> 10) & 3u) == 0) {
    const uint32_t imm8 = imm12 & 0xffu;
    switch ((imm12 >> 8) & 3u) {
      case 0:
        return imm8;
      case 1:
        return (imm8 << 16) | imm8;
      case 2:
        return (imm8 << 24) | (imm8 << 8);
      default:
        return (imm8 << 24) | (imm8 << 16) | (imm8 << 8) | imm8;
    }
  }
  const uint32_t unrotated = 0x80u | (imm12 & 0x7fu);
  return prv_ror32(unrotated, (imm12 >> 7) & 0x1fu);
}

static uint32_t prv_thumb_expand_imm_c(uint32_t imm12, bool carry_in, bool *carry_out) {
  const uint32_t val = prv_thumb_expand_imm(imm12);
  *carry_out = (((imm12 >> 10) & 3u) == 0) ? carry_in : (((val >> 31) & 1u) != 0);
  return val;
}

static int32_t prv_thumb32_branch_imm(uint16_t insn, uint16_t insn2) {
  const uint32_t s = (insn >> 10) & 1u;
  const uint32_t j1 = (insn2 >> 13) & 1u;
  const uint32_t j2 = (insn2 >> 11) & 1u;
  const uint32_t i1 = ~(j1 ^ s) & 1u;
  const uint32_t i2 = ~(j2 ^ s) & 1u;
  int32_t imm32 = (int32_t)((s << 24) | (i1 << 23) | (i2 << 22) |
                            ((insn & 0x3ffu) << 12) | ((insn2 & 0x7ffu) << 1));
  if (s) {
    imm32 |= (int32_t)0xfe000000;
  }
  return imm32;
}

static bool prv_cond_holds(const ArmCpu *cpu, uint32_t cond) {
  const uint32_t n = (cpu->cpsr & CPSR_N) != 0;
  const uint32_t z = (cpu->cpsr & CPSR_Z) != 0;
  const uint32_t c = (cpu->cpsr & CPSR_C) != 0;
  const uint32_t v = (cpu->cpsr & CPSR_V) != 0;
  switch (cond) {
    case 0:
      return z;
    case 1:
      return !z;
    case 2:
      return c;
    case 3:
      return !c;
    case 4:
      return n;
    case 5:
      return !n;
    case 6:
      return v;
    case 7:
      return !v;
    case 8:
      return c && !z;
    case 9:
      return !c || z;
    case 10:
      return n == v;
    case 11:
      return n != v;
    case 12:
      return !z && n == v;
    case 13:
      return z || n != v;
    default:
      return false;
  }
}

static int32_t prv_thumb32_bcond_imm(uint16_t insn, uint16_t insn2) {
  const uint32_t s = (insn >> 10) & 1u;
  const uint32_t j1 = (insn2 >> 13) & 1u;
  const uint32_t j2 = (insn2 >> 11) & 1u;
  int32_t imm32 = (int32_t)((s << 20) | (j2 << 19) | (j1 << 18) | ((insn & 0x3fu) << 12) |
                            ((insn2 & 0x7ffu) << 1));
  if (s) {
    imm32 |= (int32_t)0xffe00000;
  }
  return imm32;
}

//! Only the compares set flags from inside an IT block. Every other 16-bit data-processing
//! encoding is shared with its flag-setting form -- moveq r0, #11 and movs r0, #11 are both
//! 0x200b -- so the block is what tells them apart, and a stray write here decides the
//! condition of the instruction after it.
static bool prv_16bit_sets_flags_in_it(uint16_t insn) {
  return (insn & 0xf800u) == 0x2800u ||  // cmp imm8
         (insn & 0xffc0u) == 0x4280u ||  // cmp reg
         (insn & 0xffc0u) == 0x42c0u ||  // cmn reg
         (insn & 0xffc0u) == 0x4200u ||  // tst reg
         (insn & 0xff00u) == 0x4500u;    // cmp high reg
}

static void prv_step_inner(ArmCpu *cpu);

void arm_isa_step(ArmCpu *cpu) {
  uint16_t peek = 0;
  const bool keep_flags = (cpu->it_state & 0x0f) != 0 &&
                          prv_read16(cpu, cpu->r[ARM_PC], &peek) && !prv_is_thumb32(peek) &&
                          (peek & 0xff00u) != 0xbf00u && !prv_16bit_sets_flags_in_it(peek);
  const uint32_t cpsr = cpu->cpsr;
  prv_step_inner(cpu);
  if (keep_flags) {
    cpu->cpsr = cpsr;
  }
}

static void prv_step_inner(ArmCpu *cpu) {
  const uint32_t pc = cpu->r[ARM_PC];
  if (!prv_in_code(cpu, pc, 2)) {
    cpu->os_target = pc;
    cpu->stop = ARM_INTERP_OS_CALL;
    return;
  }

  uint16_t insn;
  if (!prv_read16(cpu, pc, &insn)) {
    cpu->fault_line = (uint16_t)__LINE__;
    cpu->stop = ARM_INTERP_FAULT;
    return;
  }
  cpu->r[ARM_PC] = pc + 2;

  uint16_t insn2 = 0;
  const bool thumb32 = prv_is_thumb32(insn);
  if (thumb32) {
    if (!prv_read16(cpu, pc + 2, &insn2)) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
      return;
    }
    cpu->r[ARM_PC] = pc + 4;
  }

  if ((cpu->it_state & 0x0f) != 0 && (insn & 0xff00) != 0xbf00) {
    const uint32_t cond = cpu->it_state >> 4;
    const bool run = prv_cond_holds(cpu, cond);
    const uint8_t lo = (uint8_t)((cpu->it_state & 0x1f) << 1);
    cpu->it_state = (uint8_t)((cpu->it_state & 0xe0) | (lo & 0x1f));
    if ((cpu->it_state & 0x0f) == 0) {
      cpu->it_state = 0;
    }
    if (!run) {
      return;
    }
  }

  if (thumb32) {

    if ((insn & 0xf800) == 0xf000) {
      // BL / BLX
      if ((insn2 & 0xc000) == 0xc000) {
        const uint32_t next = pc + 4;
        cpu->r[ARM_LR] = next | 1u;
        prv_bx(cpu, next + (uint32_t)prv_thumb32_branch_imm(insn, insn2));
        return;
      }
      // B.W (T4)
      if ((insn2 & 0xc000) == 0x8000 && (insn2 & 0x1000)) {
        prv_bx(cpu, pc + 4 + (uint32_t)prv_thumb32_branch_imm(insn, insn2));
        return;
      }
      // B<cond>.W (T3)
      if ((insn2 & 0xd000) == 0x8000) {
        const uint32_t cond = (insn >> 6) & 0xfu;
        if (cond < 0xe) {
          if (prv_cond_holds(cpu, cond)) {
            prv_bx(cpu, pc + 4 + (uint32_t)prv_thumb32_bcond_imm(insn, insn2));
          }
          return;
        }
      }
    }

    // MOVW Rd, #imm16
    if ((insn & 0xf3f0) == 0xf240) {
      const uint32_t imm4 = insn & 0xfu;
      const uint32_t i = (insn >> 10) & 1u;
      const uint32_t imm3 = (insn2 >> 12) & 7u;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t imm8 = insn2 & 0xffu;
      if (rd < 15 && (insn2 & 0x8000) == 0) {
        cpu->r[rd] = (imm4 << 12) | (i << 11) | (imm3 << 8) | imm8;
        return;
      }
    }

    // CLZ Rd, Rm
    if ((insn & 0xfff0) == 0xfab0 && (insn2 & 0xf0f0) == 0xf080) {
      const uint32_t rm = insn & 0xfu;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t rm2 = insn2 & 0xfu;
      if (rd < 15 && rm == rm2 && rm < 15) {
        const uint32_t val = cpu->r[rm];
        cpu->r[rd] = val ? (uint32_t)__builtin_clz(val) : 32u;
        return;
      }
    }

    // MOVT Rd, #imm16
    if ((insn & 0xf3f0) == 0xf2c0) {
      const uint32_t imm4 = insn & 0xfu;
      const uint32_t i = (insn >> 10) & 1u;
      const uint32_t imm3 = (insn2 >> 12) & 7u;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t imm8 = insn2 & 0xffu;
      if (rd < 15 && (insn2 & 0x8000) == 0) {
        const uint32_t imm16 = (imm4 << 12) | (i << 11) | (imm3 << 8) | imm8;
        cpu->r[rd] = (cpu->r[rd] & 0xffffu) | (imm16 << 16);
        return;
      }
    }

    // MOV Rd, #modified-imm (T2)
    if ((insn & 0xfbef) == 0xf04f) {
      const uint32_t i = (insn >> 10) & 1u;
      const uint32_t s = (insn >> 4) & 1u;
      const uint32_t imm3 = (insn2 >> 12) & 7u;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t imm8 = insn2 & 0xffu;
      if (rd < 15 && (insn2 & 0x8000) == 0) {
        bool imm_c = (cpu->cpsr & CPSR_C) != 0;
        const uint32_t imm32 = prv_thumb_expand_imm_c((i << 11) | (imm3 << 8) | imm8,
                                                      (cpu->cpsr & CPSR_C) != 0, &imm_c);
        cpu->r[rd] = imm32;
        if (s) {
          prv_set_nz(cpu, imm32);
          cpu->cpsr = imm_c ? (cpu->cpsr | CPSR_C) : (cpu->cpsr & ~CPSR_C);
        }
        return;
      }
    }

    // STRD / LDRD (T1)
    if ((insn & 0xfe40) == 0xe840) {
      const uint32_t rn = insn & 0xfu;
      const uint32_t rt = insn2 >> 12;
      const uint32_t rt2 = (insn2 >> 8) & 0xfu;
      const uint32_t imm = (insn2 & 0xffu) * 4u;
      const bool p = (insn & 0x100) != 0;
      const bool u = (insn & 0x80) != 0;
      const bool w = (insn & 0x20) != 0;
      const bool load = (insn & 0x10) != 0;
      if (rt < 15 && rt2 < 15 && (rn < 15 || load)) {
        const uint32_t base = (rn == ARM_PC) ? ((pc + 4) & ~3u) : cpu->r[rn];
        const uint32_t offset_addr = u ? (base + imm) : (base - imm);
        const uint32_t addr = p ? offset_addr : base;
        if (load) {
          uint32_t lo, hi;
          if (!prv_read32(cpu, addr, &lo) || !prv_read32(cpu, addr + 4, &hi)) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
          cpu->r[rt] = lo;
          cpu->r[rt2] = hi;
        } else if (!prv_write32(cpu, addr, cpu->r[rt]) ||
                   !prv_write32(cpu, addr + 4, cpu->r[rt2])) {
          cpu->fault_line = (uint16_t)__LINE__;
          cpu->stop = ARM_INTERP_FAULT;
          return;
        }
        if ((w || !p) && rn != ARM_PC) {
          cpu->r[rn] = offset_addr;
        }
        return;
      }
    }

    // LDMIA.W Rn{!}, {reglist}  (includes POP.W)
    if ((insn & 0xffd0) == 0xe890) {
      const uint32_t rn = insn & 0xfu;
      const bool writeback = (insn & 0x20) != 0;
      if ((insn2 & 0x2000) == 0 && insn2 != 0) {
        if (!prv_ldmia(cpu, rn, insn2, writeback)) {
          cpu->fault_line = (uint16_t)__LINE__;
          cpu->stop = ARM_INTERP_FAULT;
        }
        return;
      }
    }

    // STMDB.W Rn{!}, {reglist}  (includes PUSH.W)
    if ((insn & 0xffd0) == 0xe900) {
      const uint32_t rn = insn & 0xfu;
      const bool writeback = (insn & 0x20) != 0;
      if ((insn2 & 0x2000) == 0 && insn2 != 0 && rn < 15) {
        if (!prv_stmdb(cpu, rn, insn2, writeback)) {
          cpu->fault_line = (uint16_t)__LINE__;
          cpu->stop = ARM_INTERP_FAULT;
        }
        return;
      }
    }

    // LDMDB.W Rn{!}, {reglist}  (includes POP.W)
    if ((insn & 0xffd0) == 0xe910) {
      const uint32_t rn = insn & 0xfu;
      const bool writeback = (insn & 0x20) != 0;
      if ((insn2 & 0x2000) == 0 && insn2 != 0 && rn < 15) {
        if (!prv_ldmdb(cpu, rn, insn2, writeback)) {
          cpu->fault_line = (uint16_t)__LINE__;
          cpu->stop = ARM_INTERP_FAULT;
        }
        return;
      }
    }

    // TBB / TBH [Rn, Rm]
    if ((insn & 0xfff0) == 0xe8d0 && (insn2 & 0xffe0) == 0xf000) {
      const uint32_t rn = insn & 0xfu;
      const uint32_t rm = insn2 & 0xfu;
      const bool half = (insn2 & 0x10) != 0;
      if (rm < 15) {
        // The table starts immediately after the instruction. Word-aligning that address --
        // which the literal loads do need -- drags the base back two bytes whenever the TBB
        // itself sits at an odd halfword, and every entry read then belongs to another case.
        const uint32_t base = (rn == ARM_PC) ? (pc + 4) : cpu->r[rn];
        const uint32_t index = cpu->r[rm];
        uint32_t entry = 0;
        if (half) {
          uint16_t v16;
          if (!prv_read16(cpu, base + (index << 1), &v16)) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
          entry = v16;
        } else {
          uint8_t v8;
          if (!prv_read8(cpu, base + index, &v8)) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
          entry = v8;
        }
        prv_bx(cpu, (pc + 4) + (entry << 1));
        return;
      }
    }

    // LDR/LDRB/LDRH/LDRSB/LDRSH (literal). Bit 7 is the direction: a literal pool sitting
    // behind the instruction is reached with U=0, which the [Rn, #imm12] forms below do not
    // cover because they assume an addition.
    {
      const uint32_t lit = insn & 0xff7fu;
      if ((lit == 0xf81fu || lit == 0xf83fu || lit == 0xf85fu || lit == 0xf91fu ||
           lit == 0xf93fu) &&
          (insn2 >> 12) < 15) {
        const uint32_t rt = insn2 >> 12;
        const uint32_t imm12 = insn2 & 0xfffu;
        const uint32_t base = cpu->r[ARM_PC] & ~3u;
        const uint32_t addr = (insn & 0x80u) ? (base + imm12) : (base - imm12);
        const bool is_signed = (insn & 0x0100u) != 0;
        const bool halfword = (lit == 0xf83fu) || (lit == 0xf93fu);
        bool ok;
        if (lit == 0xf85fu) {
          ok = prv_read32(cpu, addr, &cpu->r[rt]);
        } else if (halfword) {
          uint16_t v16;
          ok = prv_read16(cpu, addr, &v16);
          if (ok) {
            cpu->r[rt] = is_signed ? (uint32_t)(int32_t)(int16_t)v16 : v16;
          }
        } else {
          uint8_t v8;
          ok = prv_read8(cpu, addr, &v8);
          if (ok) {
            cpu->r[rt] = is_signed ? (uint32_t)(int32_t)(int8_t)v8 : v8;
          }
        }
        if (!ok) {
          cpu->fault_line = (uint16_t)__LINE__;
          cpu->stop = ARM_INTERP_FAULT;
        }
        return;
      }
    }

    // PLD / PLI: a hint with Rt = PC. Nothing to do, but it must not fault. The size bits
    // have to be part of the test -- only the byte-sized loads are hints, and `ldr.w pc, [sp], #4`
    // is a function return, not a preload.
    if ((insn & 0xfe70) == 0xf810 && (insn2 >> 12) == 0xfu) {
      return;
    }

    // STRB/LDRB/STRH/LDRH/STR/LDR [Rn, #imm12] (LDR literal when Rn=PC)
    if ((insn & 0xff80) == 0xf880) {
      const uint32_t op = (insn >> 4) & 7u;
      const uint32_t rn = insn & 0xfu;
      const uint32_t rt = insn2 >> 12;
      const uint32_t imm12 = insn2 & 0xfffu;
      if (op <= 5 && rt < 15) {
        uint32_t addr;
        if (rn == ARM_PC) {
          const uint32_t base = cpu->r[ARM_PC] & ~3u;
          addr = (insn & 0x80u) ? (base + imm12) : (base - imm12);
        } else {
          addr = cpu->r[rn] + imm12;
        }
        const bool load = (op & 1u) != 0;
        const uint32_t size = 1u << (op >> 1);
        if (load) {
          if (size == 1) {
            uint8_t v8;
            if (!prv_read8(cpu, addr, &v8)) {
              cpu->fault_line = (uint16_t)__LINE__;
              cpu->stop = ARM_INTERP_FAULT;
              return;
            }
            cpu->r[rt] = v8;
          } else if (size == 2) {
            uint16_t v16;
            if (!prv_read16(cpu, addr, &v16)) {
              cpu->fault_line = (uint16_t)__LINE__;
              cpu->stop = ARM_INTERP_FAULT;
              return;
            }
            cpu->r[rt] = v16;
          } else if (!prv_read32(cpu, addr, &cpu->r[rt])) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
        } else if (size == 1) {
          if (!prv_write8(cpu, addr, (uint8_t)cpu->r[rt])) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
        } else if (size == 2) {
          if (!prv_write16(cpu, addr, (uint16_t)cpu->r[rt])) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
        } else if (!prv_write32(cpu, addr, cpu->r[rt])) {
          cpu->fault_line = (uint16_t)__LINE__;
          cpu->stop = ARM_INTERP_FAULT;
          return;
        }
        return;
      }
    }

    // STR/LDR T4 [Rn, #+/-imm8]{!}  and post-index
    if ((insn & 0xff80) == 0xf800 && (insn2 & 0x0800) != 0) {
      const uint32_t op = (insn >> 4) & 7u;
      const uint32_t rn = insn & 0xfu;
      const uint32_t rt = insn2 >> 12;
      const uint32_t imm8 = insn2 & 0xffu;
      const bool pre = (insn2 & 0x400) != 0;
      const bool add = (insn2 & 0x200) != 0;
      const bool wb = (insn2 & 0x100) != 0;
      const bool load = (op & 1u) != 0;
      if (op <= 5 && rn < 15 && (rt < 15 || (load && rt == ARM_PC))) {
        const uint32_t offset = add ? imm8 : (0u - imm8);
        const uint32_t addr = pre ? (cpu->r[rn] + offset) : cpu->r[rn];
        const uint32_t size = 1u << (op >> 1);
        if (load) {
          uint32_t val;
          if (size == 1) {
            uint8_t v8;
            if (!prv_read8(cpu, addr, &v8)) {
              cpu->fault_line = (uint16_t)__LINE__;
              cpu->stop = ARM_INTERP_FAULT;
              return;
            }
            val = v8;
          } else if (size == 2) {
            uint16_t v16;
            if (!prv_read16(cpu, addr, &v16)) {
              cpu->fault_line = (uint16_t)__LINE__;
              cpu->stop = ARM_INTERP_FAULT;
              return;
            }
            val = v16;
          } else if (!prv_read32(cpu, addr, &val)) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
          if (wb || !pre) {
            cpu->r[rn] += offset;
          }
          if (rt == ARM_PC) {
            prv_bx(cpu, val);
          } else {
            cpu->r[rt] = val;
          }
        } else if (size == 1) {
          if (!prv_write8(cpu, addr, (uint8_t)cpu->r[rt])) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
          if (wb || !pre) {
            cpu->r[rn] += offset;
          }
        } else if (size == 2) {
          if (!prv_write16(cpu, addr, (uint16_t)cpu->r[rt])) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
          if (wb || !pre) {
            cpu->r[rn] += offset;
          }
        } else if (!prv_write32(cpu, addr, cpu->r[rt])) {
          cpu->fault_line = (uint16_t)__LINE__;
          cpu->stop = ARM_INTERP_FAULT;
          return;
        } else if (wb || !pre) {
          cpu->r[rn] += offset;
        }
        return;
      }
    }

    // STR/LDR [Rn, Rm, LSL #imm2]
    if ((insn & 0xff80) == 0xf800 && (insn2 & 0x0fc0) == 0) {
      const uint32_t op = (insn >> 4) & 7u;
      const uint32_t rn = insn & 0xfu;
      const uint32_t rt = insn2 >> 12;
      const uint32_t rm = insn2 & 0xfu;
      const uint32_t shift = (insn2 >> 4) & 3u;
      if (op <= 5 && rt < 15 && rn < 15 && rm < 15) {
        const uint32_t addr = cpu->r[rn] + (cpu->r[rm] << shift);
        const bool load = (op & 1u) != 0;
        const uint32_t size = 1u << (op >> 1);
        if (load) {
          if (size == 1) {
            uint8_t v8;
            if (!prv_read8(cpu, addr, &v8)) {
              cpu->fault_line = (uint16_t)__LINE__;
              cpu->stop = ARM_INTERP_FAULT;
              return;
            }
            cpu->r[rt] = v8;
          } else if (size == 2) {
            uint16_t v16;
            if (!prv_read16(cpu, addr, &v16)) {
              cpu->fault_line = (uint16_t)__LINE__;
              cpu->stop = ARM_INTERP_FAULT;
              return;
            }
            cpu->r[rt] = v16;
          } else if (!prv_read32(cpu, addr, &cpu->r[rt])) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
        } else if (size == 1) {
          if (!prv_write8(cpu, addr, (uint8_t)cpu->r[rt])) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
        } else if (size == 2) {
          if (!prv_write16(cpu, addr, (uint16_t)cpu->r[rt])) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
        } else if (!prv_write32(cpu, addr, cpu->r[rt])) {
          cpu->fault_line = (uint16_t)__LINE__;
          cpu->stop = ARM_INTERP_FAULT;
          return;
        }
        return;
      }
    }

    // LDRSB.W / LDRSH.W [Rn, #imm12]  (Rn=PC is literal)
    if ((insn & 0xffd0) == 0xf990) {
      const uint32_t rn = insn & 0xfu;
      const uint32_t rt = insn2 >> 12;
      const uint32_t imm12 = insn2 & 0xfffu;
      if (rt < 15) {
        const uint32_t addr = (rn == ARM_PC) ? (((pc + 4) & ~3u) + imm12) : (cpu->r[rn] + imm12);
        if (insn & 0x20) {
          uint16_t v16;
          if (!prv_read16(cpu, addr, &v16)) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
          cpu->r[rt] = (uint32_t)(int32_t)(int16_t)v16;
        } else {
          uint8_t v8;
          if (!prv_read8(cpu, addr, &v8)) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
          cpu->r[rt] = (uint32_t)(int32_t)(int8_t)v8;
        }
        return;
      }
    }

    // LDRSB / LDRSH T4 [Rn, #+/-imm8]{!} and register [Rn, Rm, LSL]
    if ((insn & 0xffd0) == 0xf910) {
      const uint32_t rn = insn & 0xfu;
      const uint32_t rt = insn2 >> 12;
      const bool half = (insn & 0x20) != 0;
      if (rt < 15 && rn < 15) {
        uint32_t addr;
        bool wb = false;
        uint32_t wb_val = 0;
        if (insn2 & 0x0800) {
          const uint32_t imm8 = insn2 & 0xffu;
          const bool pre = (insn2 & 0x400) != 0;
          const bool add = (insn2 & 0x200) != 0;
          const int32_t offset = add ? (int32_t)imm8 : -(int32_t)imm8;
          addr = pre ? (cpu->r[rn] + (uint32_t)offset) : cpu->r[rn];
          wb = (insn2 & 0x100) != 0 || !pre;
          wb_val = cpu->r[rn] + (uint32_t)offset;
        } else if ((insn2 & 0x0fc0) == 0) {
          const uint32_t rm = insn2 & 0xfu;
          const uint32_t shift = (insn2 >> 4) & 3u;
          if (rm >= 15) {
            prv_undef(cpu, insn, insn2);
            return;
          }
          addr = cpu->r[rn] + (cpu->r[rm] << shift);
        } else {
          prv_undef(cpu, insn, insn2);
          return;
        }
        if (half) {
          uint16_t v16;
          if (!prv_read16(cpu, addr, &v16)) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
          cpu->r[rt] = (uint32_t)(int32_t)(int16_t)v16;
        } else {
          uint8_t v8;
          if (!prv_read8(cpu, addr, &v8)) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
          cpu->r[rt] = (uint32_t)(int32_t)(int8_t)v8;
        }
        if (wb) {
          cpu->r[rn] = wb_val;
        }
        return;
      }
    }

    // UBFX / SBFX
    if (((insn & 0xfff0) == 0xf3c0 || (insn & 0xfff0) == 0xf340) && (insn2 & 0x8000) == 0 &&
        (insn2 & 0x20) == 0) {
      const uint32_t rn = insn & 0xfu;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t lsb = ((insn2 >> 10) & 0x1cu) | ((insn2 >> 6) & 3u);
      const uint32_t width = (insn2 & 0x1fu) + 1u;
      if (rd < 15 && rn < 15 && lsb + width <= 32) {
        uint32_t val = (cpu->r[rn] >> lsb) & (0xffffffffu >> (32 - width));
        if ((insn & 0xfff0) == 0xf340) {
          const uint32_t sign = 1u << (width - 1u);
          if (val & sign) {
            val |= ~(sign - 1u);
          }
        }
        cpu->r[rd] = val;
        return;
      }
    }

    // BFI / BFC
    if ((insn & 0xfff0) == 0xf360 && (insn2 & 0x8000) == 0 && (insn2 & 0x20) == 0) {
      const uint32_t rn = insn & 0xfu;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t lsb = ((insn2 >> 10) & 0x1cu) | ((insn2 >> 6) & 3u);
      const uint32_t msb = insn2 & 0x1fu;
      if (rd < 15 && msb >= lsb) {
        const uint32_t width = msb - lsb + 1u;
        const uint32_t mask = (0xffffffffu >> (32 - width)) << lsb;
        uint32_t val = cpu->r[rd] & ~mask;
        if (rn != ARM_PC) {
          val |= (cpu->r[rn] << lsb) & mask;
        }
        cpu->r[rd] = val;
        return;
      }
    }

    // UXTB.W / UXTH.W / SXTB.W / SXTH.W  and SXTAB/SXTAH/UXTAB/UXTAH
    if ((insn & 0xff80) == 0xfa00 && (insn2 & 0xf080) == 0xf080) {
      const uint32_t rn = insn & 0xfu;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t rm = insn2 & 0xfu;
      const uint32_t rot = ((insn2 >> 4) & 3u) * 8u;
      const bool byte = (insn & 0x40) != 0;
      const bool sign = (insn & 0x10) == 0;
      if (rd < 15 && rm < 15 && ((insn & 0x30) == 0 || (insn & 0x30) == 0x10)) {
        uint32_t src = prv_ror32(cpu->r[rm], rot);
        if (byte) {
          src = sign ? (uint32_t)(int32_t)(int8_t)src : (src & 0xffu);
        } else {
          src = sign ? (uint32_t)(int32_t)(int16_t)src : (src & 0xffffu);
        }
        cpu->r[rd] = (rn == ARM_PC) ? src : (cpu->r[rn] + src);
        return;
      }
    }

    // LSL/LSR/ASR/ROR.W Rd, Rm, Rs -- bit 4 is the S bit, so the flag-setting forms live here
    // too and must not be masked out.
    if ((insn & 0xff80) == 0xfa00 && (insn2 & 0xf0f0) == 0xf000) {
      const uint32_t s = (insn >> 4) & 1u;
      const uint32_t type = (insn >> 5) & 3u;
      const uint32_t rm = insn & 0xfu;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t rs = insn2 & 0xfu;
      if (rd < 15 && rm < 15 && rs < 15) {
        uint32_t amount = cpu->r[rs] & 0xffu;
        uint32_t val = cpu->r[rm];
        const bool carry = prv_shift_reg_carry(val, type, amount, (cpu->cpsr & CPSR_C) != 0);
        if (amount != 0) {
          switch (type) {
            case 0:
              val = (amount >= 32) ? 0 : (val << amount);
              break;
            case 1:
              val = (amount >= 32) ? 0 : (val >> amount);
              break;
            case 2:
              val = (uint32_t)((int32_t)val >> (amount >= 32 ? 31 : (int32_t)amount));
              break;
            default:
              val = prv_ror32(val, amount);
              break;
          }
        }
        cpu->r[rd] = val;
        if (s) {
          prv_set_nz(cpu, val);
          cpu->cpsr = carry ? (cpu->cpsr | CPSR_C) : (cpu->cpsr & ~CPSR_C);
        }
        return;
      }
    }

    // REV.W / REV16.W / RBIT / REVSH.W
    if (insn == 0xfa9f && (insn2 & 0xf0c0) == 0xf080) {
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t rm = insn2 & 0xfu;
      const uint32_t op = (insn2 >> 4) & 3u;
      if (rd < 15 && rm < 15) {
        const uint32_t src = cpu->r[rm];
        uint32_t val;
        if (op == 0) {
          val = __builtin_bswap32(src);
        } else if (op == 1) {
          val = ((src & 0xff00ff00u) >> 8) | ((src & 0x00ff00ffu) << 8);
        } else if (op == 2) {
          val = 0;
          for (int i = 0; i < 32; ++i) {
            if (src & (1u << i)) {
              val |= 1u << (31 - i);
            }
          }
        } else {
          val = (uint32_t)(int32_t)(int16_t)((uint16_t)((src << 8) | ((src >> 8) & 0xffu)));
        }
        cpu->r[rd] = val;
        return;
      }
    }

    // MUL.W Rd, Rn, Rm
    if ((insn & 0xfff0) == 0xfb00 && (insn2 & 0xf0f0) == 0xf000) {
      const uint32_t rn = insn & 0xfu;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t rm = insn2 & 0xfu;
      if (rd < 15 && rn < 15 && rm < 15) {
        cpu->r[rd] = cpu->r[rn] * cpu->r[rm];
        return;
      }
    }

    // MLA / MLS
    if ((insn & 0xfff0) == 0xfb00 && ((insn2 & 0x00f0) == 0 || (insn2 & 0x00f0) == 0x10)) {
      const uint32_t rn = insn & 0xfu;
      const uint32_t ra = insn2 >> 12;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t rm = insn2 & 0xfu;
      if (rd < 15 && rn < 15 && rm < 15 && ra < 15) {
        const uint32_t prod = cpu->r[rn] * cpu->r[rm];
        cpu->r[rd] = ((insn2 & 0x00f0) == 0x10) ? (cpu->r[ra] - prod) : (cpu->r[ra] + prod);
        return;
      }
    }

    // UMULL / UMLAL / SMULL / SMLAL
    /* SMULL / UMULL / SMLAL / UMLAL. The accumulating forms were not decoded at all, and the
     * accumulate flag was read from an op2 pattern that belongs to UMAAL -- so a guest doing
     * 64-bit multiply-accumulate, which is how software double-precision multiply is built, met an
     * undefined instruction instead. */
    if ((insn & 0xff90) == 0xfb80 && (insn2 & 0x00f0) == 0x0000) {
      const uint32_t rn = insn & 0xfu;
      const uint32_t rdlo = insn2 >> 12;
      const uint32_t rdhi = (insn2 >> 8) & 0xfu;
      const uint32_t rm = insn2 & 0xfu;
      if (rdlo < 15 && rdhi < 15 && rn < 15 && rm < 15 && rdlo != rdhi) {
        // 0xfb80 SMULL, 0xfba0 UMULL, 0xfbc0 SMLAL, 0xfbe0 UMLAL: bit 5 picks unsigned, bit 6
        // picks accumulate.
        const bool is_signed = (insn & 0x0020u) == 0;
        const bool accumulate = (insn & 0x0040u) != 0;
        uint64_t prod;
        if (is_signed) {
          prod = (uint64_t)((int64_t)(int32_t)cpu->r[rn] * (int64_t)(int32_t)cpu->r[rm]);
        } else {
          prod = (uint64_t)cpu->r[rn] * (uint64_t)cpu->r[rm];
        }
        if (accumulate) {
          prod += ((uint64_t)cpu->r[rdhi] << 32) | cpu->r[rdlo];
        }
        cpu->r[rdlo] = (uint32_t)prod;
        cpu->r[rdhi] = (uint32_t)(prod >> 32);
        return;
      }
    }

    // SDIV / UDIV
    if (((insn & 0xfff0) == 0xfb90 || (insn & 0xfff0) == 0xfbb0) && (insn2 & 0xf0f0) == 0xf0f0) {
      const uint32_t rn = insn & 0xfu;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t rm = insn2 & 0xfu;
      if (rd < 15 && rn < 15 && rm < 15) {
        const uint32_t d = cpu->r[rm];
        if (d == 0) {
          cpu->r[rd] = 0;
        } else if ((insn & 0xfff0) == 0xfb90) {
          cpu->r[rd] = (uint32_t)((int32_t)cpu->r[rn] / (int32_t)d);
        } else {
          cpu->r[rd] = cpu->r[rn] / d;
        }
        return;
      }
    }

    // CLZ
    if (insn == 0xfabf && (insn2 & 0xf0f0) == 0xf080) {
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t rm = insn2 & 0xfu;
      if (rd < 15 && rm < 15) {
        cpu->r[rd] = cpu->r[rm] ? (uint32_t)__builtin_clz(cpu->r[rm]) : 32u;
        return;
      }
    }

    // Data-processing (modified immediate): AND/ORR/EOR/ADD/SUB/...
    if ((insn & 0xf800) == 0xf000 && (insn2 & 0x8000) == 0) {
      const uint32_t op = (insn >> 5) & 0x1fu;
      const uint32_t rn = insn & 0xfu;
      const uint32_t s = (insn >> 4) & 1u;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t i = (insn >> 10) & 1u;
      const uint32_t imm3 = (insn2 >> 12) & 7u;
      const uint32_t imm8 = insn2 & 0xffu;
      const uint32_t c = (cpu->cpsr & CPSR_C) ? 1u : 0u;
      bool imm_c = (c != 0);
      const uint32_t imm32 =
          prv_thumb_expand_imm_c((i << 11) | (imm3 << 8) | imm8, (c != 0), &imm_c);
      const uint32_t a = (rn == ARM_PC) ? 0 : cpu->r[rn];
      uint32_t val = 0;
      bool write = (rd != ARM_PC);
      bool handled = true;
      bool flags_set = false;
      switch (op) {
        case 0x00:
          val = a & imm32;
          break;
        case 0x01:
          val = a & ~imm32;
          break;
        case 0x02:
          val = (rn == ARM_PC) ? imm32 : (a | imm32);
          break;
        case 0x03:
          val = (rn == ARM_PC) ? ~imm32 : (a | ~imm32);
          break;
        case 0x04:
          val = a ^ imm32;
          break;
        case 0x08:
          val = prv_add_with_carry(cpu, a, imm32, 0u, s);
          flags_set = s;
          break;
        case 0x0a:
          val = prv_add_with_carry(cpu, a, imm32, c, s);
          flags_set = s;
          break;
        case 0x0b:
          val = prv_add_with_carry(cpu, a, ~imm32, c, s);
          flags_set = s;
          break;
        case 0x0d:
          val = prv_add_with_carry(cpu, a, ~imm32, 1u, s);
          flags_set = s;
          break;
        case 0x0e:
          val = prv_add_with_carry(cpu, ~a, imm32, 1u, s);
          flags_set = s;
          break;
        default:
          handled = false;
          break;
      }
      if (handled) {
        if (write && rd < 15) {
          cpu->r[rd] = val;
        }
        if (s && !flags_set) {
          prv_set_nz(cpu, val);
          cpu->cpsr = imm_c ? (cpu->cpsr | CPSR_C) : (cpu->cpsr & ~CPSR_C);
        }
        return;
      }
    }

    // ADD.W / SUB.W Rd, Rn, #imm12 (T4)
    if ((insn & 0xfbe0) == 0xf200 || (insn & 0xfbe0) == 0xf2a0) {
      const uint32_t i = (insn >> 10) & 1u;
      const uint32_t rn = insn & 0xfu;
      const uint32_t imm3 = (insn2 >> 12) & 7u;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t imm8 = insn2 & 0xffu;
      if (rd < 15 && (insn2 & 0x8000) == 0) {
        const uint32_t imm12 = (i << 11) | (imm3 << 8) | imm8;
        const uint32_t a = (rn == ARM_PC) ? ((pc + 4) & ~3u) : cpu->r[rn];
        cpu->r[rd] = ((insn & 0xfbe0) == 0xf2a0) ? (a - imm12) : (a + imm12);
        return;
      }
    }

    // Data-processing (register): AND/ORR/EOR/ADD/SUB Rd, Rn, Rm{, shift}
    if ((insn & 0xfe00) == 0xea00 && (insn2 & 0x8000) == 0) {
      const uint32_t op = (insn >> 5) & 0xfu;
      const uint32_t rn = insn & 0xfu;
      const uint32_t s = (insn >> 4) & 1u;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t rm = insn2 & 0xfu;
      const uint32_t imm3 = (insn2 >> 12) & 7u;
      const uint32_t imm2 = (insn2 >> 6) & 3u;
      const uint32_t type = (insn2 >> 4) & 3u;
      if (rm < 15 && (rd < 15 || s)) {
        const uint32_t c = (cpu->cpsr & CPSR_C) ? 1u : 0u;
        bool shift_c = (c != 0);
        const uint32_t b =
            prv_shift_imm_c(cpu->r[rm], type, (imm3 << 2) | imm2, (c != 0), &shift_c);
        const uint32_t a = (rn == ARM_PC) ? 0 : cpu->r[rn];
        uint32_t val = 0;
        bool write = (rd < 15);
        bool handled = true;
        bool flags_set = false;
        switch (op) {
          case 0x0:
            val = a & b;
            break;
          case 0x1:
            val = a & ~b;
            break;
          case 0x2:
            val = (rn == ARM_PC) ? b : (a | b);
            break;
          case 0x3:
            val = (rn == ARM_PC) ? ~b : (a | ~b);
            break;
          case 0x4:
            val = a ^ b;
            break;
          case 0x8:
            val = prv_add_with_carry(cpu, a, b, 0u, s);
            flags_set = s;
            break;
          case 0xa:
            val = prv_add_with_carry(cpu, a, b, c, s);
            flags_set = s;
            break;
          case 0xb:
            val = prv_add_with_carry(cpu, a, ~b, c, s);
            flags_set = s;
            break;
          case 0xd:
            val = prv_add_with_carry(cpu, a, ~b, 1u, s);
            flags_set = s;
            break;
          case 0xe:
            val = prv_add_with_carry(cpu, ~a, b, 1u, s);
            flags_set = s;
            break;
          default:
            handled = false;
            break;
        }
        if (handled) {
          if (write) {
            cpu->r[rd] = val;
          }
          if (s && !flags_set) {
            prv_set_nz(cpu, val);
            cpu->cpsr = shift_c ? (cpu->cpsr | CPSR_C) : (cpu->cpsr & ~CPSR_C);
          }
          return;
        }
      }
    }

    // MVN Rd, #modified-imm
    if ((insn & 0xfbef) == 0xf06f) {
      const uint32_t i = (insn >> 10) & 1u;
      const uint32_t s = (insn >> 4) & 1u;
      const uint32_t imm3 = (insn2 >> 12) & 7u;
      const uint32_t rd = (insn2 >> 8) & 0xfu;
      const uint32_t imm8 = insn2 & 0xffu;
      if (rd < 15 && (insn2 & 0x8000) == 0) {
        bool imm_c = (cpu->cpsr & CPSR_C) != 0;
        const uint32_t imm32 = ~prv_thumb_expand_imm_c((i << 11) | (imm3 << 8) | imm8,
                                                       (cpu->cpsr & CPSR_C) != 0, &imm_c);
        cpu->r[rd] = imm32;
        if (s) {
          prv_set_nz(cpu, imm32);
          cpu->cpsr = imm_c ? (cpu->cpsr | CPSR_C) : (cpu->cpsr & ~CPSR_C);
        }
        return;
      }
    }

    // NOP.W / hints / DSB / DMB / ISB
    if ((insn == 0xf3af && (insn2 & 0xf000) == 0x8000) ||
        (insn == 0xf3bf && (insn2 & 0xff00) == 0x8f00)) {
      return;
    }

    // STMIA.W Rn{!}, {reglist}
    if ((insn & 0xffd0) == 0xe880) {
      const uint32_t rn = insn & 0xfu;
      const bool writeback = (insn & 0x20) != 0;
      if ((insn2 & 0x2000) == 0 && insn2 != 0 && rn < 15) {
        uint32_t addr = cpu->r[rn];
        for (int i = 0; i <= 15; ++i) {
          if ((insn2 & (1u << i)) == 0) {
            continue;
          }
          if (!prv_write32(cpu, addr, cpu->r[i])) {
            cpu->fault_line = (uint16_t)__LINE__;
            cpu->stop = ARM_INTERP_FAULT;
            return;
          }
          addr += 4;
        }
        if (writeback) {
          cpu->r[rn] = addr;
        }
        return;
      }
    }

    prv_undef(cpu, insn, insn2);
    return;
  }

  // lsls / lsrs / asrs rd, rm, #imm5
  if ((insn & 0xe000) == 0x0000 && ((insn >> 11) & 3u) != 3u) {
    const uint32_t op = (insn >> 11) & 3u;
    const uint32_t imm5 = (insn >> 6) & 0x1fu;
    const uint32_t rm = (insn >> 3) & 7u;
    const uint32_t rd = insn & 7u;
    if (op > 2) {
      prv_undef(cpu, insn, 0);
      return;
    }
    bool carry = (cpu->cpsr & CPSR_C) != 0;
    const uint32_t val =
        prv_shift_imm_c(cpu->r[rm], op, imm5, (cpu->cpsr & CPSR_C) != 0, &carry);
    cpu->r[rd] = val;
    prv_set_nz(cpu, val);
    cpu->cpsr = carry ? (cpu->cpsr | CPSR_C) : (cpu->cpsr & ~CPSR_C);
    return;
  }

  // adds rd, #imm8
  if ((insn & 0xf800) == 0x3000) {
    const uint32_t rd = (insn >> 8) & 7;
    const uint32_t val = prv_add_with_carry(cpu, cpu->r[rd], (insn & 0xff), 0u, true);
    cpu->r[rd] = val;
    return;
  }

  // subs rd, #imm8
  if ((insn & 0xf800) == 0x3800) {
    const uint32_t rd = (insn >> 8) & 7;
    const uint32_t val = prv_add_with_carry(cpu, cpu->r[rd], ~(uint32_t)(insn & 0xff), 1u, true);
    cpu->r[rd] = val;
    return;
  }

  // cmp rn, #imm8
  if ((insn & 0xf800) == 0x2800) {
    const uint32_t rn = (insn >> 8) & 7;
    (void)prv_add_with_carry(cpu, cpu->r[rn], ~(uint32_t)(insn & 0xff), 1u, true);
    return;
  }

  // movs rd, #imm8
  if ((insn & 0xf800) == 0x2000) {
    const uint32_t rd = (insn >> 8) & 7;
    const uint32_t imm = insn & 0xff;
    cpu->r[rd] = imm;
    prv_set_nz(cpu, imm);
    return;
  }

  // ands/eors/lsls/lsrs/asrs/adcs/sbcs/rors/tst/rsbs/cmp/cmn/orrs/muls/bics/mvns
  if ((insn & 0xfc00) == 0x4000) {
    const uint32_t op = (insn >> 6) & 0xfu;
    const uint32_t rm = (insn >> 3) & 7u;
    const uint32_t rd = insn & 7u;
    const uint32_t a = cpu->r[rd];
    const uint32_t b = cpu->r[rm];
    uint32_t val = a;
    bool write = true;
    bool flags_set = false;
    bool set_shift_c = false;
    bool shift_carry = (cpu->cpsr & CPSR_C) != 0;
    //! A shift by a register takes its amount from the low byte only: r5 = 0x100 shifts by
    //! nothing, not by 32.
    const uint32_t amount = b & 0xffu;
    switch (op) {
      case 0:
        val = a & b;
        break;
      case 1:
        val = a ^ b;
        break;
      case 2:
        val = (amount >= 32u) ? 0 : (a << amount);
        shift_carry = prv_shift_reg_carry(a, 0, b, shift_carry);
        set_shift_c = true;
        break;
      case 3:
        val = (amount >= 32u) ? 0 : (a >> amount);
        shift_carry = prv_shift_reg_carry(a, 1, b, shift_carry);
        set_shift_c = true;
        break;
      case 4:
        val = (uint32_t)((int32_t)a >> ((amount >= 32u) ? 31 : (int32_t)amount));
        shift_carry = prv_shift_reg_carry(a, 2, b, shift_carry);
        set_shift_c = true;
        break;
      case 5:
        val = prv_add_with_carry(cpu, a, b, (cpu->cpsr & CPSR_C) ? 1u : 0u, true);
        flags_set = true;
        break;
      case 6:
        val = prv_add_with_carry(cpu, a, ~b, (cpu->cpsr & CPSR_C) ? 1u : 0u, true);
        flags_set = true;
        break;
      case 7: {
        const uint32_t amt = amount & 31u;
        val = (amt == 0) ? a : ((a >> amt) | (a << (32 - amt)));
        if (amount != 0) {
          shift_carry = ((val >> 31) & 1u) != 0;
          set_shift_c = true;
        }
        break;
      }
      case 8:
        val = a & b;
        write = false;
        break;
      case 9:
        val = prv_add_with_carry(cpu, 0u, ~b, 1u, true);
        flags_set = true;
        break;
      case 10:
        val = prv_add_with_carry(cpu, a, ~b, 1u, true);
        flags_set = true;
        write = false;
        break;
      case 11:
        val = prv_add_with_carry(cpu, a, b, 0u, true);
        flags_set = true;
        write = false;
        break;
      case 12:
        val = a | b;
        break;
      case 13:
        val = a * b;
        break;
      case 14:
        val = a & ~b;
        break;
      case 15:
        val = ~b;
        break;
    }
    if (write) {
      cpu->r[rd] = val;
    }
    if (!flags_set) {
      prv_set_nz(cpu, val);
      if (set_shift_c) {
        cpu->cpsr = shift_carry ? (cpu->cpsr | CPSR_C) : (cpu->cpsr & ~CPSR_C);
      }
    }
    return;
  }

  // adds rd, rn, rm
  if ((insn & 0xfe00) == 0x1800) {
    const uint32_t rd = insn & 7;
    const uint32_t rn = (insn >> 3) & 7;
    const uint32_t rm = (insn >> 6) & 7;
    const uint32_t val = prv_add_with_carry(cpu, cpu->r[rn], cpu->r[rm], 0u, true);
    cpu->r[rd] = val;
    return;
  }

  // subs rd, rn, rm
  if ((insn & 0xfe00) == 0x1a00) {
    const uint32_t rd = insn & 7;
    const uint32_t rn = (insn >> 3) & 7;
    const uint32_t rm = (insn >> 6) & 7;
    const uint32_t val = prv_add_with_carry(cpu, cpu->r[rn], ~cpu->r[rm], 1u, true);
    cpu->r[rd] = val;
    return;
  }

  // adds/subs rd, rn, #imm3
  if ((insn & 0xfc00) == 0x1c00) {
    const uint32_t rd = insn & 7u;
    const uint32_t rn = (insn >> 3) & 7u;
    const uint32_t imm3 = (insn >> 6) & 7u;
    const uint32_t val = (insn & 0x200)
        ? prv_add_with_carry(cpu, cpu->r[rn], ~imm3, 1u, true)
        : prv_add_with_carry(cpu, cpu->r[rn], imm3, 0u, true);
    cpu->r[rd] = val;
    return;
  }

  // ldr/str [rn, rm]
  if ((insn & 0xf000) == 0x5000) {
    const uint32_t rd = insn & 7u;
    const uint32_t rn = (insn >> 3) & 7u;
    const uint32_t rm = (insn >> 6) & 7u;
    const uint32_t addr = cpu->r[rn] + cpu->r[rm];
    const uint32_t op = (insn >> 9) & 7u;
    if (op == 0) {
      if (!prv_write32(cpu, addr, cpu->r[rd])) {
        cpu->fault_line = (uint16_t)__LINE__;
        cpu->stop = ARM_INTERP_FAULT;
      }
    } else if (op == 1) {
      if (!prv_write16(cpu, addr, (uint16_t)cpu->r[rd])) {
        cpu->fault_line = (uint16_t)__LINE__;
        cpu->stop = ARM_INTERP_FAULT;
      }
    } else if (op == 2) {
      if (!prv_write8(cpu, addr, (uint8_t)cpu->r[rd])) {
        cpu->fault_line = (uint16_t)__LINE__;
        cpu->stop = ARM_INTERP_FAULT;
      }
    } else if (op == 3) {
      uint8_t v8;
      if (!prv_read8(cpu, addr, &v8)) {
        cpu->fault_line = (uint16_t)__LINE__;
        cpu->stop = ARM_INTERP_FAULT;
        return;
      }
      cpu->r[rd] = (uint32_t)(int32_t)(int8_t)v8;
    } else if (op == 4) {
      uint32_t val;
      if (!prv_read32(cpu, addr, &val)) {
        cpu->fault_line = (uint16_t)__LINE__;
        cpu->stop = ARM_INTERP_FAULT;
        return;
      }
      cpu->r[rd] = val;
    } else if (op == 5) {
      uint16_t v16;
      if (!prv_read16(cpu, addr, &v16)) {
        cpu->fault_line = (uint16_t)__LINE__;
        cpu->stop = ARM_INTERP_FAULT;
        return;
      }
      cpu->r[rd] = v16;
    } else if (op == 6) {
      uint8_t v8;
      if (!prv_read8(cpu, addr, &v8)) {
        cpu->fault_line = (uint16_t)__LINE__;
        cpu->stop = ARM_INTERP_FAULT;
        return;
      }
      cpu->r[rd] = v8;
    } else {
      uint16_t v16;
      if (!prv_read16(cpu, addr, &v16)) {
        cpu->fault_line = (uint16_t)__LINE__;
        cpu->stop = ARM_INTERP_FAULT;
        return;
      }
      cpu->r[rd] = (uint32_t)(int32_t)(int16_t)v16;
    }
    return;
  }

  // stmia / ldmia rn!, {list}
  if ((insn & 0xf000) == 0xc000) {
    const uint32_t rn = (insn >> 8) & 7u;
    const uint16_t list = insn & 0xffu;
    if (list == 0) {
      prv_undef(cpu, insn, 0);
      return;
    }
    if (insn & 0x800) {
      if (!prv_ldmia(cpu, rn, list, true)) {
        cpu->fault_line = (uint16_t)__LINE__;
        cpu->stop = ARM_INTERP_FAULT;
      }
    } else {
      uint32_t addr = cpu->r[rn];
      for (int i = 0; i < 8; ++i) {
        if ((list & (1u << i)) == 0) {
          continue;
        }
        if (!prv_write32(cpu, addr, cpu->r[i])) {
          cpu->fault_line = (uint16_t)__LINE__;
          cpu->stop = ARM_INTERP_FAULT;
          return;
        }
        addr += 4;
      }
      // A store writes back even when Rn is in the list; only LDM skips it.
      cpu->r[rn] = addr;
    }
    return;
  }

  // ldr rd, [pc, #imm8]
  if ((insn & 0xf800) == 0x4800) {
    const uint32_t rd = (insn >> 8) & 7;
    const uint32_t addr = ((pc + 4) & ~3u) + (uint32_t)(insn & 0xff) * 4u;
    uint32_t val;
    if (!prv_read32(cpu, addr, &val)) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
      return;
    }
    cpu->r[rd] = val;
    return;
  }

  // ldr rd, [rn, #imm5]
  if ((insn & 0xf800) == 0x6800) {
    const uint32_t rd = insn & 7;
    const uint32_t rn = (insn >> 3) & 7;
    const uint32_t imm = ((insn >> 6) & 0x1f) * 4u;
    uint32_t val;
    if (!prv_read32(cpu, cpu->r[rn] + imm, &val)) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
      return;
    }
    cpu->r[rd] = val;
    return;
  }

  // strb rd, [rn, #imm5]
  if ((insn & 0xf800) == 0x7000) {
    const uint32_t rd = insn & 7;
    const uint32_t rn = (insn >> 3) & 7;
    const uint32_t imm = (insn >> 6) & 0x1f;
    if (!prv_write8(cpu, cpu->r[rn] + imm, (uint8_t)cpu->r[rd])) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
      return;
    }
    return;
  }

  // ldrb rd, [rn, #imm5]
  if ((insn & 0xf800) == 0x7800) {
    const uint32_t rd = insn & 7;
    const uint32_t rn = (insn >> 3) & 7;
    const uint32_t imm = (insn >> 6) & 0x1f;
    uint8_t val;
    if (!prv_read8(cpu, cpu->r[rn] + imm, &val)) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
      return;
    }
    cpu->r[rd] = val;
    return;
  }

  // strh rd, [rn, #imm5]
  if ((insn & 0xf800) == 0x8000) {
    const uint32_t rd = insn & 7;
    const uint32_t rn = (insn >> 3) & 7;
    const uint32_t imm = ((insn >> 6) & 0x1f) * 2u;
    const uint32_t addr = cpu->r[rn] + imm;
    /* Through the accessor, not straight into the image. These two encodings reached for the image
     * buffer directly and refused anything outside it, so a guest holding a pointer the firmware
     * gave it -- a TouchEvent, say -- faulted the moment it read a halfword field. Every other
     * load/store encoding already goes through prv_read/prv_write, which also allow the app's own
     * RAM region and word-aligned firmware reads. */
    if (!prv_write16(cpu, addr, (uint16_t)cpu->r[rd])) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
      return;
    }
    return;
  }

  // ldrh rd, [rn, #imm5]
  if ((insn & 0xf800) == 0x8800) {
    const uint32_t rd = insn & 7;
    const uint32_t rn = (insn >> 3) & 7;
    const uint32_t imm = ((insn >> 6) & 0x1f) * 2u;
    const uint32_t addr = cpu->r[rn] + imm;
    uint16_t val;
    if (!prv_read16(cpu, addr, &val)) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
      return;
    }
    cpu->r[rd] = val;
    return;
  }

  // str rd, [rn, #imm5]
  if ((insn & 0xf800) == 0x6000) {
    const uint32_t rd = insn & 7;
    const uint32_t rn = (insn >> 3) & 7;
    const uint32_t imm = ((insn >> 6) & 0x1f) * 4u;
    if (!prv_write32(cpu, cpu->r[rn] + imm, cpu->r[rd])) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
    }
    return;
  }

  // special data / branch exchange
  if ((insn & 0xfc00) == 0x4400) {
    const uint32_t op = (insn >> 8) & 3;
    const uint32_t rm = (insn >> 3) & 0xf;
    const uint32_t rd = (insn & 7) | ((insn >> 4) & 8);
    if (op == 2) {  // mov
      uint32_t val = cpu->r[rm];
      if (rm == ARM_PC) {
        val = pc + 4;
      }
      if (rd == ARM_PC) {
        prv_bx(cpu, val);
      } else {
        cpu->r[rd] = val;
      }
      return;
    }
    if (op == 3) {  // bx / blx rm
      uint32_t dest = cpu->r[rm];
      if (rm == ARM_PC) {
        dest = pc + 4;
      }
      if (insn & 0x80) {
        cpu->r[ARM_LR] = (pc + 2) | 1u;
      }
      prv_bx(cpu, dest);
      return;
    }
    if (op == 0) {  // add rd, rm
      const uint32_t addend = (rm == ARM_PC) ? (pc + 4) : cpu->r[rm];
      if (rm == ARM_PC) {
        static int s_pic;
        static char line[96];
        if (s_pic < 8) {
          dbgserial_putstr_fmt(line, sizeof(line),
                               "[rv] arm_app: add-pc rd=%" PRIu32 " pc=0x%" PRIx32 " lit=0x%" PRIx32
                               " -> 0x%" PRIx32,
                               rd, pc, cpu->r[rd], cpu->r[rd] + addend);
          s_pic++;
        }
      }
      cpu->r[rd] += addend;
      return;
    }
    if (op == 1) {  // cmp rd, rm
      const uint32_t a = cpu->r[rd];
      const uint32_t b = (rm == ARM_PC) ? (pc + 4) : cpu->r[rm];
      (void)prv_add_with_carry(cpu, a, ~b, 1u, true);
      return;
    }
    prv_undef(cpu, insn, 0);
    return;
  }

  // adr rd, #imm8
  if ((insn & 0xf800) == 0xa000) {
    const uint32_t rd = (insn >> 8) & 7;
    cpu->r[rd] = ((pc + 4) & ~3u) + (uint32_t)(insn & 0xff) * 4u;
    return;
  }

  // add rd, sp, #imm8
  if ((insn & 0xf800) == 0xa800) {
    const uint32_t rd = (insn >> 8) & 7;
    cpu->r[rd] = cpu->r[ARM_SP] + (uint32_t)(insn & 0xff) * 4u;
    return;
  }

  // str rd, [sp, #imm8]
  if ((insn & 0xf800) == 0x9000) {
    const uint32_t rd = (insn >> 8) & 7;
    const uint32_t addr = cpu->r[ARM_SP] + (uint32_t)(insn & 0xff) * 4u;
    if (!prv_write32(cpu, addr, cpu->r[rd])) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
    }
    return;
  }

  // ldr rd, [sp, #imm8]
  if ((insn & 0xf800) == 0x9800) {
    const uint32_t rd = (insn >> 8) & 7;
    const uint32_t addr = cpu->r[ARM_SP] + (uint32_t)(insn & 0xff) * 4u;
    uint32_t val;
    if (!prv_read32(cpu, addr, &val)) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
      return;
    }
    cpu->r[rd] = val;
    return;
  }

  // sxth/sxtb/uxth/uxtb
  if ((insn & 0xff00) == 0xb200) {
    const uint32_t rm = (insn >> 3) & 7u;
    const uint32_t rd = insn & 7u;
    const uint32_t src = cpu->r[rm];
    uint32_t val;
    switch ((insn >> 6) & 3u) {
      case 0:
        val = (uint32_t)(int32_t)(int16_t)src;
        break;
      case 1:
        val = (uint32_t)(int32_t)(int8_t)src;
        break;
      case 2:
        val = src & 0xffffu;
        break;
      default:
        val = src & 0xffu;
        break;
    }
    cpu->r[rd] = val;
    return;
  }

  // rev / rev16 / revsh
  if ((insn & 0xff00) == 0xba00) {
    const uint32_t rm = (insn >> 3) & 7u;
    const uint32_t rd = insn & 7u;
    const uint32_t src = cpu->r[rm];
    const uint32_t op = (insn >> 6) & 3u;
    uint32_t val;
    if (op == 0) {
      val = __builtin_bswap32(src);
    } else if (op == 1) {
      val = ((src & 0xff00ff00u) >> 8) | ((src & 0x00ff00ffu) << 8);
    } else if (op == 3) {
      // Bottom two bytes only: an unmasked src >> 8 drags byte 2 into the result.
      val = (uint32_t)(int32_t)(int16_t)(((src & 0xffu) << 8) | ((src >> 8) & 0xffu));
    } else {
      prv_undef(cpu, insn, 0);
      return;
    }
    cpu->r[rd] = val;
    return;
  }

  // add/sub sp
  if ((insn & 0xff00) == 0xb000) {
    const uint32_t imm = (insn & 0x7f) * 4u;
    if (insn & 0x80) {
      cpu->r[ARM_SP] -= imm;
    } else {
      cpu->r[ARM_SP] += imm;
    }
    return;
  }

  // push
  if ((insn & 0xfe00) == 0xb400) {
    if (!prv_push(cpu, insn & 0xff, (insn & 0x100) != 0)) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
    }
    return;
  }

  // pop
  if ((insn & 0xfe00) == 0xbc00) {
    if (!prv_pop(cpu, insn & 0xff, (insn & 0x100) != 0)) {
      cpu->fault_line = (uint16_t)__LINE__;
      cpu->stop = ARM_INTERP_FAULT;
    }
    return;
  }

  // svc
  if ((insn & 0xff00) == 0xdf00) {
    cpu->os_target = insn & 0xff;
    cpu->stop = ARM_INTERP_SVC;
    return;
  }

  // cbz / cbnz
  if ((insn & 0xf500) == 0xb100) {
    const uint32_t rt = insn & 7u;
    const bool nz = (insn & 0x800) != 0;
    const bool is_zero = cpu->r[rt] == 0;
    if (nz != is_zero) {
      const uint32_t imm5 = (insn >> 3) & 0x1fu;
      const uint32_t i = (insn >> 9) & 1u;
      const uint32_t imm = (i << 6) | (imm5 << 1);
      prv_bx(cpu, pc + 4 + imm);
    }
    return;
  }

  // b (unconditional)
  if ((insn & 0xf800) == 0xe000) {
    int32_t imm = (int32_t)(insn & 0x7ff);
    if (imm & 0x400) {
      imm |= ~0x7ff;
    }
    prv_bx(cpu, pc + 4 + (uint32_t)(imm << 1));
    return;
  }

  // b<cond>
  if ((insn & 0xf000) == 0xd000 && (insn & 0x0f00) < 0x0e00) {
    const uint32_t cond = (insn >> 8) & 0xfu;
    if (prv_cond_holds(cpu, cond)) {
      int32_t imm = (int32_t)(insn & 0xff);
      if (imm & 0x80) {
        imm |= ~0xff;
      }
      prv_bx(cpu, pc + 4 + (uint32_t)(imm << 1));
    }
    return;
  }

  // nop / it
  if ((insn & 0xff00) == 0xbf00) {
    if ((insn & 0x0f) != 0) {
      cpu->it_state = (uint8_t)insn;
    }
    return;
  }

  // bkpt
  if ((insn & 0xff00) == 0xbe00) {
    return;
  }

  prv_undef(cpu, insn, 0);
}

const char *arm_interp_stop_str(ArmInterpStop stop) {
  switch (stop) {
    case ARM_INTERP_OS_CALL:
      return "os_call";
    case ARM_INTERP_SVC:
      return "svc";
    case ARM_INTERP_EXIT:
      return "exit";
    case ARM_INTERP_UNDEF:
      return "undef";
    case ARM_INTERP_FAULT:
      return "fault";
    case ARM_INTERP_LIMIT:
      return "limit";
  }
  return "unknown";
}

/* The bridge in arm_thumb_interp.c reaches the guest only through these. Keeping the
 * implementation static and exporting thin wrappers leaves the decoder itself untouched. */

bool arm_isa_in_code(const ArmCpu *cpu, uint32_t addr, uint32_t need) {
  return prv_in_code(cpu, addr, need);
}

bool arm_isa_in_mem(const ArmCpu *cpu, uint32_t addr, uint32_t need) {
  return prv_in_mem(cpu, addr, need);
}

bool arm_isa_copy_to(ArmCpu *cpu, uint32_t addr, const void *in, uint32_t n) {
  return prv_copy_to(cpu, addr, in, n);
}
