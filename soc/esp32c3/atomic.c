/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * Software atomic operations for rv32imc (no A extension).
 * ESP32-C3 is single-core, so disabling interrupts is sufficient.
 */

#include <stdint.h>
#include <stdbool.h>

static inline unsigned long prv_disable_interrupts(void) {
  unsigned long mstatus;
  __asm__ volatile("csrrci %0, mstatus, 8" : "=r"(mstatus));
  return mstatus;
}

static inline void prv_restore_interrupts(unsigned long mstatus) {
  __asm__ volatile("csrw mstatus, %0" :: "r"(mstatus));
}

uint16_t __sync_and_and_fetch_2(volatile void *vptr, uint16_t val) {
  uint16_t *ptr = (uint16_t *)vptr;
  unsigned long saved = prv_disable_interrupts();
  uint16_t result = *ptr & val;
  *ptr = result;
  prv_restore_interrupts(saved);
  return result;
}

bool __atomic_test_and_set(volatile void *ptr, int memorder) {
  (void)memorder;
  unsigned long saved = prv_disable_interrupts();
  volatile unsigned char *p = (volatile unsigned char *)ptr;
  bool was_set = (*p != 0);
  *p = 1;
  prv_restore_interrupts(saved);
  return was_set;
}

/* C11 atomics, which GCC turns into these library calls on this core. Named
 * through asm labels: defining the __atomic_* names directly conflicts with
 * the compiler's own declarations of them. */
#define PRV_ATOMIC_FETCH(N, T, NAME, OP)                                                  \
  T prv_atomic_fetch_##NAME##_##N(volatile void *ptr, T val, int memorder) __asm__(     \
      "__atomic_fetch_" #NAME "_" #N);                                                  \
  T prv_atomic_fetch_##NAME##_##N(volatile void *ptr, T val, int memorder) {            \
    (void)memorder;                                                                     \
    volatile T *p = (volatile T *)ptr;                                                  \
    unsigned long saved = prv_disable_interrupts();                                     \
    T old = *p;                                                                         \
    *p = (T)(old OP val);                                                               \
    prv_restore_interrupts(saved);                                                      \
    return old;                                                                         \
  }

#define PRV_ATOMIC_SIZE(N, T)                                                             \
  PRV_ATOMIC_FETCH(N, T, add, +)                                                        \
  PRV_ATOMIC_FETCH(N, T, sub, -)                                                        \
  PRV_ATOMIC_FETCH(N, T, and, &)                                                        \
  PRV_ATOMIC_FETCH(N, T, or, |)                                                         \
  PRV_ATOMIC_FETCH(N, T, xor, ^)                                                        \
  T prv_atomic_load_##N(const volatile void *ptr, int memorder) __asm__(                \
      "__atomic_load_" #N);                                                             \
  T prv_atomic_load_##N(const volatile void *ptr, int memorder) {                       \
    (void)memorder;                                                                     \
    return *(const volatile T *)ptr;                                                    \
  }                                                                                     \
  void prv_atomic_store_##N(volatile void *ptr, T val, int memorder) __asm__(           \
      "__atomic_store_" #N);                                                            \
  void prv_atomic_store_##N(volatile void *ptr, T val, int memorder) {                  \
    (void)memorder;                                                                     \
    *(volatile T *)ptr = val;                                                           \
  }                                                                                     \
  T prv_atomic_exchange_##N(volatile void *ptr, T val, int memorder) __asm__(           \
      "__atomic_exchange_" #N);                                                         \
  T prv_atomic_exchange_##N(volatile void *ptr, T val, int memorder) {                  \
    (void)memorder;                                                                     \
    volatile T *p = (volatile T *)ptr;                                                  \
    unsigned long saved = prv_disable_interrupts();                                     \
    T old = *p;                                                                         \
    *p = val;                                                                           \
    prv_restore_interrupts(saved);                                                      \
    return old;                                                                         \
  }                                                                                     \
  bool prv_atomic_compare_exchange_##N(volatile void *ptr, void *expected, T desired,   \
                                       bool weak, int success, int failure) __asm__(    \
      "__atomic_compare_exchange_" #N);                                                 \
  bool prv_atomic_compare_exchange_##N(volatile void *ptr, void *expected, T desired,   \
                                       bool weak, int success, int failure) {           \
    (void)weak;                                                                         \
    (void)success;                                                                      \
    (void)failure;                                                                      \
    volatile T *p = (volatile T *)ptr;                                                  \
    T *e = (T *)expected;                                                               \
    unsigned long saved = prv_disable_interrupts();                                     \
    const bool equal = (*p == *e);                                                      \
    if (equal) {                                                                        \
      *p = desired;                                                                     \
    } else {                                                                            \
      *e = *p;                                                                          \
    }                                                                                   \
    prv_restore_interrupts(saved);                                                      \
    return equal;                                                                       \
  }

PRV_ATOMIC_SIZE(1, uint8_t)
PRV_ATOMIC_SIZE(2, uint16_t)
PRV_ATOMIC_SIZE(4, uint32_t)
