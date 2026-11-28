/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * ESP32-C6 flash implementation.
 *
 * The ESP32-C6 maps its internal SPI flash at 0x42000000 (instruction bus), so
 * reads are plain memory dereferences and FlashAddress values here are mapped
 * addresses, not offsets.
 *
 * Writes and erases go through the ROM's SPI flash routines. The awkward part
 * is that the firmware executes XIP out of the same chip: the instruction cache
 * has to be suspended for the duration, which means the code doing it cannot
 * itself be in flash, and no interrupt may run while it is. Hence the .iram.text
 * placement and the mstatus.MIE mask around each operation.
 *
 * Cost of that: a 4KB erase blocks interrupts for tens of milliseconds. Writes
 * are a page at a time and much cheaper. Callers should erase sparingly.
 */

#include <errno.h>

#include <pbl/drivers/flash.h>
#include <pbl/drivers/flash/esp32c6.h>
#include <pbl/kernel/sched.h>
#include <pbl/kernel/thread.h>

#include "flash_region/flash_region.h"


#include <string.h>
#include <stdint.h>

/* ROM routines, from ESP-IDF's esp32c6.rom.ld. Addressed directly because this
 * port does not link against the ROM linker scripts.
 *
 * Cast at each call site rather than held in variables on purpose: a static
 * pointer lives in .rodata, which is in flash, and the code below runs with the
 * flash cache suspended. Written this way the address is an immediate the
 * compiler materialises in registers, so nothing is fetched from flash. */
typedef int (*RomSpiflashEraseSector)(uint32_t sector_num);
typedef int (*RomSpiflashWrite)(uint32_t dest_addr, const uint32_t *src, int32_t len);
typedef int (*RomSpiflashUnlock)(void);
typedef uint32_t (*RomCacheSuspend)(void);
typedef void (*RomCacheResume)(uint32_t autoload);
typedef void (*RomCacheInvalidate)(void);

/*
 * Addresses from esp-rom-sys/ld/esp32c6/rom/esp32c6.rom.ld in the vendored
 * esp-hal. Every one of these differs from the C3's, which is the whole reason
 * they cannot be forked: the C3's values all matched its own rom.ld, and
 * calling flash erase at a C3 address on this part jumps into unrelated ROM
 * code with the flash cache suspended.
 *
 *                               C3          C6
 *   spiflash_erase_sector   0x40000128  0x40000144
 *   spiflash_write          0x4000012c  0x4000014c
 *   spiflash_unlock         0x40000140  0x40000154
 *   spiflash_config_param   0x40000134  0x40000160
 *   Cache_Suspend_ICache    0x40000524  0x40000698
 *   Cache_Resume_ICache     0x40000528  0x4000069c
 *   Cache_Invalidate_All    0x400004d8  0x4000064c
 *
 * Note the C6 also has _-prefixed variants of the spiflash symbols at the C3's
 * addresses (_esp_rom_spiflash_erase_sector = 0x40000128). Those are a
 * different ABI; the plain names are what the C3 driver called and what these
 * signatures match.
 */
#define ROM_SPIFLASH_ERASE_SECTOR ((RomSpiflashEraseSector)0x40000144)
#define ROM_SPIFLASH_WRITE        ((RomSpiflashWrite)0x4000014c)
#define ROM_SPIFLASH_UNLOCK       ((RomSpiflashUnlock)0x40000154)
#define ROM_CACHE_SUSPEND         ((RomCacheSuspend)0x40000698)
#define ROM_CACHE_RESUME          ((RomCacheResume)0x4000069c)
#define ROM_CACHE_INVALIDATE      ((RomCacheInvalidate)0x4000064c)

/* esp_rom_spiflash_config_param(deviceId, chip_size, block_size, sector_size,
 * page_size, status_mask). The ROM's erase and write routines range-check
 * against the chip parameters this fills in, and direct boot never sets them:
 * every erase came back ESP_ROM_SPIFLASH_RESULT_ERR until this was called. */
typedef int (*RomSpiflashConfigParam)(uint32_t device_id, uint32_t chip_size, uint32_t block_size,
                                      uint32_t sector_size, uint32_t page_size,
                                      uint32_t status_mask);
#define ROM_SPIFLASH_CONFIG_PARAM ((RomSpiflashConfigParam)0x40000160)

/* The 16MB part on the ESP32-C6-Touch-AMOLED-2.06, and the geometry
 * flash_region_esp32c6.h is built around. The ROM range-checks erases and
 * writes against the chip size configured here, so a 4MB value would refuse
 * every write past the first quarter of the part -- which is all of the
 * filesystem. */
#define FLASH_CHIP_SIZE_BYTES 0x1000000u
#define FLASH_STATUS_MASK     0xffffu

#define IRAM_TEXT __attribute__((section(".iram.text"), noinline))

/* Physical offset of a mapped flash address. */
static uint32_t prv_offset(uint32_t addr) {
  return addr - FLASH_REGION_BASE_ADDRESS;
}

/* Runs with the cache suspended, so everything it touches must be in RAM or
 * ROM: no flash literals, no calls into flash-resident code, no interrupts. */
static IRAM_TEXT int prv_flash_op(bool erase, uint32_t offset, const uint32_t *src, int32_t len) {
  uint32_t mstatus;
  uint32_t autoload;
  int rv;

  __asm volatile("csrrci %0, mstatus, 0x8" : "=r"(mstatus));  /* clear MIE */
  autoload = ROM_CACHE_SUSPEND();

  rv = ROM_SPIFLASH_UNLOCK();
  if (rv == 0) {
    if (erase) {
      rv = ROM_SPIFLASH_ERASE_SECTOR(offset / SUBSECTOR_SIZE_BYTES);
    } else {
      rv = ROM_SPIFLASH_WRITE(offset, src, len);
    }
  }

  ROM_CACHE_INVALIDATE();
  ROM_CACHE_RESUME(autoload);
  __asm volatile("csrw mstatus, %0" ::"r"(mstatus));

  return rv;
}

static int prv_init(const struct pbl_flash *flash) {
  /* device_id 0 keeps whatever the ROM already detected; the sizes are what
   * its bounds checks need. */
  if (ROM_SPIFLASH_CONFIG_PARAM(0, FLASH_CHIP_SIZE_BYTES, SECTOR_SIZE_BYTES,
                                SUBSECTOR_SIZE_BYTES, PAGE_SIZE_BYTES,
                                FLASH_STATUS_MASK) != 0) {
    return -EIO;
  }

  return 0;
}

static int prv_read(const struct pbl_flash *flash, uint32_t addr, void *buf, size_t len) {
  /* Flash is XIP-mapped — direct pointer dereference */
  memcpy(buf, (const void *)(uintptr_t)addr, len);
  return 0;
}

/* The ROM write takes a word-aligned source, and PFS hands us arbitrary
 * pointers and lengths. Stage through RAM rather than requiring alignment of
 * every caller. */
static uint32_t s_write_buf[PAGE_SIZE_BYTES / sizeof(uint32_t)];

/* Write up to the end of the page @p addr is in; returns the bytes written. */
static int prv_write_page(uint32_t addr, const uint8_t *data, size_t len) {
  /* The ROM write wants a word-aligned destination and a whole number of
   * words, while PFS writes short records at arbitrary offsets. Widen the
   * request to word boundaries and pad the edges with 0xff, which leaves those
   * flash bits untouched -- programming can only clear bits, so writing ones
   * is a no-op. */
  const uint32_t offset = prv_offset(addr);
  const uint32_t start = offset & ~3u;
  const uint32_t lead = offset - start;
  const uint32_t page_left = PAGE_SIZE_BYTES - (start % PAGE_SIZE_BYTES);
  const uint32_t room = page_left - lead;
  const uint32_t this_len = (len < room) ? (uint32_t)len : room;
  const uint32_t padded = (lead + this_len + 3u) & ~3u;

  memset(s_write_buf, 0xff, padded);
  memcpy((uint8_t *)s_write_buf + lead, data, this_len);

  if (prv_flash_op(false, start, s_write_buf, (int32_t)padded) != 0) {
    return -EIO;
  }

  return (int)this_len;
}

static int prv_write(const struct pbl_flash *flash, uint32_t addr, const void *buf, size_t len) {
  const uint8_t *data = buf;

  while (len > 0U) {
    const int written = prv_write_page(addr, data, len);
    if (written < 0) {
      return written;
    }
    addr += (uint32_t)written;
    data += written;
    len -= (size_t)written;
  }

  return 0;
}

/* The ROM routines are synchronous, so an erase has finished when this returns. */
static int prv_erase(const struct pbl_flash *flash, uint32_t addr, uint32_t size) {
  /* No 64KB block erase here: a sector is erased as its subsectors, which keeps
   * each interrupts-off window to a single 4KB erase. */
  const uint32_t offset = prv_offset(addr) & ~(size - 1U);

  for (uint32_t done = 0; done < size; done += SUBSECTOR_SIZE_BYTES) {
    if (prv_flash_op(true, offset + done, NULL, 0) != 0) {
      return -EIO;
    }

    /* An erase holds interrupts off for tens of milliseconds, and callers erase
     * many subsectors in a row -- installing an app from the phone erases dozens.
     * Back to back that starves the radio until the link drops and the transfer
     * fails with a PutBytes error. Give the Bluetooth task a scheduling window
     * between erases; writes are a page at a time and do not need this. */
    if (pbl_kernel_is_running()) {
      pbl_thread_sleep(PBL_TICKS(1));
    }
  }

  return 1;
}

static const struct pbl_flash_ops s_ops = {
  .init = prv_init,
  .read = prv_read,
  .write = prv_write,
  .erase = prv_erase,
};

static const struct pbl_flash_geometry s_geometry = {
  .size = FLASH_CHIP_SIZE_BYTES,
  .page_size = PAGE_SIZE_BYTES,
  .sector_size = SECTOR_SIZE_BYTES,
  .subsector_size = SUBSECTOR_SIZE_BYTES,
};

PBL_FLASH_STATE_DEFINE(pbl_flash_esp32c6);
const struct pbl_flash pbl_flash_esp32c6 =
    PBL_FLASH_INIT(pbl_flash_esp32c6, "flash", nullptr, nullptr, &s_ops, FLASH_REGION_BASE_ADDRESS,
                   &s_geometry, nullptr, nullptr);
PBL_DEVICE_REGISTER(pbl_flash_esp32c6, &pbl_flash_esp32c6.dev);
