/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * RISC-V QEMU flash driver — RAM-backed fake flash.
 *
 * Allocates a large RAM region as fake flash storage.
 * PebbleOS flash addresses (0x10000000+) are translated
 * to offsets into this RAM array. The system resource
 * .pbpack is expected to be loaded into the correct offset
 * before resource_init() runs.
 */

#include <pbl/drivers/flash.h>
#include <pbl/drivers/flash/flash_impl.h>
#include "system/status_codes.h"

#include <string.h>
#include <stdint.h>

/* Flash geometry — matches QEMU flash config */
#define FLASH_XIP_BASE     0x10000000
#define FLASH_TOTAL_SIZE   0x02000000  /* 32 MB */
#define SECTOR_SIZE        0x10000     /* 64 KB */
#define SUBSECTOR_SIZE     0x1000      /* 4 KB */
#define PAGE_SIZE          256

/* RAM-backed flash storage.
 * Full QEMU flash layout is 32MB (0x10000000 - 0x11FFFFFF).
 * Filesystem ends at offset 0x1F3FFFF. Need full 32MB.
 * QEMU virt gives 128MB RAM by default. */
#define FAKE_FLASH_SIZE  FLASH_TOTAL_SIZE
static uint8_t s_fake_flash[FAKE_FLASH_SIZE] __attribute__((aligned(4)));

static bool s_initialized;

/* Convert PebbleOS flash address to offset into our fake flash */
static inline uint32_t prv_addr_to_offset(FlashAddress addr) {
  uint32_t offset = addr - FLASH_XIP_BASE;
  if (offset >= FAKE_FLASH_SIZE) {
    offset = FAKE_FLASH_SIZE - 1;  /* Clamp to prevent overflow */
  }
  return offset;
}

/* Public API: get pointer to fake flash for loading resources */
uint8_t *riscv_flash_get_buffer(void) {
  return s_fake_flash;
}

uint32_t riscv_flash_get_xip_base(void) {
  return FLASH_XIP_BASE;
}

/* --- flash_impl API --- */

/* Embedded system resources — linked from embed_resources.o */
extern const uint8_t _binary_system_resources_pbpack_start[];
extern const uint8_t _binary_system_resources_pbpack_end[];

/* System resources bank 0 offset from flash XIP base */
#define SYSTEM_RESOURCES_OFFSET  0x620000

status_t flash_impl_init(bool coredump_mode) {
  (void)coredump_mode;

  /* Erase resource banks to 0xFF */
  memset(&s_fake_flash[SYSTEM_RESOURCES_OFFSET], 0xFF, 2 * 1024 * 1024);
  memset(&s_fake_flash[0x820000], 0xFF, 2 * 1024 * 1024);

  /* Pre-format PFS filesystem with valid erased page headers.
   * This is what pfs_format() does, but we do it directly — no flash API
   * overhead. On real hardware, the bootloader formats PFS on first boot.
   *
   * PFS PageHeader (first 12 bytes matter):
   *   [0-1] version     = 0x5001 (PFS_MAGIC=0x50, PFS_VERS=0x01)
   *   [2]   last_written = 0xFF
   *   [3]   page_flags  = 0xFE (PAGE_FLAG_ERASED_PAGE = bit0 cleared)
   *   [4-7] rsvd        = 0xFF
   *   [8-11] erase_count = 1
   */
  {
    #define FS_OFFSET    0xAB0000
    #define FS_SIZE      0x1490000
    #define FS_PAGE_SIZE 0x1000

    /* Only erase + format first 1MB. FTL will only use formatted regions.
     * Saves ~20MB of memset time on QEMU. */
    #define FS_INIT_SIZE (1 * 1024 * 1024)
    memset(&s_fake_flash[FS_OFFSET], 0xFF, FS_INIT_SIZE);

    for (uint32_t off = FS_OFFSET; off < FS_OFFSET + FS_INIT_SIZE; off += FS_PAGE_SIZE) {
      s_fake_flash[off + 0] = 0x01;  /* version lo */
      s_fake_flash[off + 1] = 0x50;  /* version hi = PFS_MAGIC */
      s_fake_flash[off + 3] = 0xFE;  /* page_flags: ERASED_PAGE */
      s_fake_flash[off + 8] = 0x01;  /* erase_count = 1 (LE) */
      s_fake_flash[off + 9] = 0x00;
      s_fake_flash[off + 10] = 0x00;
      s_fake_flash[off + 11] = 0x00;
    }
  }

  /* Copy embedded system resources into fake flash at the correct offset */
  size_t pbpack_size = _binary_system_resources_pbpack_end - _binary_system_resources_pbpack_start;
  if (SYSTEM_RESOURCES_OFFSET + pbpack_size <= FAKE_FLASH_SIZE) {
    memcpy(&s_fake_flash[SYSTEM_RESOURCES_OFFSET],
           _binary_system_resources_pbpack_start, pbpack_size);

    volatile uint8_t *uart = (volatile uint8_t *)0x10000000;
    const char *msg = "[flash] Loaded resources\r\n";
    while (*msg) *uart = *msg++;
  }

  s_initialized = true;
  return S_SUCCESS;
}

status_t flash_impl_set_burst_mode(bool enable) {
  (void)enable;
  return S_SUCCESS;
}

FlashAddress flash_impl_get_sector_base_address(FlashAddress addr) {
  return addr & ~(SECTOR_SIZE - 1);
}

FlashAddress flash_impl_get_subsector_base_address(FlashAddress addr) {
  return addr & ~(SUBSECTOR_SIZE - 1);
}

size_t flash_impl_get_capacity(void) {
  return FLASH_TOTAL_SIZE;
}

status_t flash_impl_enter_low_power_mode(void) { return S_SUCCESS; }
status_t flash_impl_exit_low_power_mode(void) { return S_SUCCESS; }

status_t flash_impl_read_sync(void *buffer, FlashAddress addr, size_t len) {
  uint32_t offset = prv_addr_to_offset(addr);
  if (offset + len > FAKE_FLASH_SIZE) {
    len = FAKE_FLASH_SIZE - offset;
  }
  memcpy(buffer, &s_fake_flash[offset], len);
  return S_SUCCESS;
}

void flash_impl_enable_write_protection(void) {}

status_t flash_impl_write_protect(FlashAddress start, FlashAddress end) {
  (void)start; (void)end;
  return S_SUCCESS;
}

status_t flash_impl_unprotect(void) { return S_SUCCESS; }

int flash_impl_write_page_begin(const void *buffer, FlashAddress addr, size_t len) {
  uint32_t offset = prv_addr_to_offset(addr);
  size_t page_offset = offset & (PAGE_SIZE - 1);
  size_t page_remaining = PAGE_SIZE - page_offset;
  size_t write_len = (len < page_remaining) ? len : page_remaining;

  if (offset + write_len <= FAKE_FLASH_SIZE) {
    memcpy(&s_fake_flash[offset], buffer, write_len);
  }
  return (int)write_len;
}

status_t flash_impl_get_write_status(void) { return S_SUCCESS; }
status_t flash_impl_write_suspend(FlashAddress addr) { (void)addr; return S_SUCCESS; }
status_t flash_impl_write_resume(FlashAddress addr) { (void)addr; return S_SUCCESS; }

status_t flash_impl_erase_subsector_begin(FlashAddress addr) {
  uint32_t offset = prv_addr_to_offset(addr);
  offset &= ~(SUBSECTOR_SIZE - 1);
  if (offset + SUBSECTOR_SIZE <= FAKE_FLASH_SIZE) {
    memset(&s_fake_flash[offset], 0xFF, SUBSECTOR_SIZE);
  }
  return S_SUCCESS;
}

status_t flash_impl_erase_sector_begin(FlashAddress addr) {
  uint32_t offset = prv_addr_to_offset(addr);
  offset &= ~(SECTOR_SIZE - 1);
  if (offset + SECTOR_SIZE <= FAKE_FLASH_SIZE) {
    memset(&s_fake_flash[offset], 0xFF, SECTOR_SIZE);
  }
  return S_SUCCESS;
}

status_t flash_impl_erase_bulk_begin(void) {
  memset(s_fake_flash, 0xFF, FAKE_FLASH_SIZE);
  return S_SUCCESS;
}

status_t flash_impl_get_erase_status(void) { return S_SUCCESS; }
uint32_t flash_impl_get_typical_subsector_erase_duration_ms(void) { return 1; }
uint32_t flash_impl_get_typical_sector_erase_duration_ms(void) { return 1; }
status_t flash_impl_erase_suspend(FlashAddress addr) { (void)addr; return S_NO_ACTION_REQUIRED; }
status_t flash_impl_erase_resume(FlashAddress addr) { (void)addr; return S_SUCCESS; }

status_t flash_impl_blank_check_subsector(FlashAddress addr) {
  uint32_t offset = prv_addr_to_offset(addr);
  offset &= ~(SUBSECTOR_SIZE - 1);
  for (size_t i = 0; i < SUBSECTOR_SIZE && (offset + i) < FAKE_FLASH_SIZE; i++) {
    if (s_fake_flash[offset + i] != 0xFF) return S_FALSE;
  }
  return S_TRUE;
}

status_t flash_impl_blank_check_sector(FlashAddress addr) {
  uint32_t offset = prv_addr_to_offset(addr);
  offset &= ~(SECTOR_SIZE - 1);
  for (size_t i = 0; i < SECTOR_SIZE && (offset + i) < FAKE_FLASH_SIZE; i++) {
    if (s_fake_flash[offset + i] != 0xFF) return S_FALSE;
  }
  return S_TRUE;
}

void flash_impl_use(void) {}
void flash_impl_release(void) {}
void flash_impl_release_many(uint32_t n) { (void)n; }

status_t flash_impl_read_security_register(uint32_t addr, uint8_t *val) {
  (void)addr; *val = 0xFF; return S_SUCCESS;
}

status_t flash_impl_security_register_is_locked(uint32_t addr, bool *locked) {
  (void)addr; *locked = false; return S_SUCCESS;
}

status_t flash_impl_erase_security_register(uint32_t addr) {
  (void)addr; return S_SUCCESS;
}

status_t flash_impl_write_security_register(uint32_t addr, uint8_t val) {
  (void)addr; (void)val; return S_SUCCESS;
}

static const FlashSecurityRegisters s_security_regs = {
  .sec_regs = NULL, .num_sec_regs = 0, .sec_reg_size = 0,
};

const FlashSecurityRegisters *flash_impl_security_registers_info(void) {
  return &s_security_regs;
}
