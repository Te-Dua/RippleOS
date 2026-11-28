/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/*
 * RISC-V QEMU ramfb display driver for PebbleOS.
 *
 * Uses QEMU's fw_cfg MMIO interface (sequential reads, DMA writes)
 * to configure a ramfb device, then writes pixels directly to RAM.
 */

#include <pbl/drivers/display/display.h>
#include "qemu_riscv_pbw.h"
#include <applib/platform.h>

#include <stdint.h>
#include <string.h>

/* Early UART for debug */
static void dbg(const char *s) {
  while (*s) { *(volatile uint8_t *)0x10000000 = *s++; }
}

/* QEMU fw_cfg MMIO on riscv virt */
#define FWCFG_BASE  0x10100000
#define FWCFG_DATA  (*(volatile uint8_t  *)(FWCFG_BASE + 0x00))
#define FWCFG_DATA16 (*(volatile uint16_t *)(FWCFG_BASE + 0x00))
#define FWCFG_DATA32 (*(volatile uint32_t *)(FWCFG_BASE + 0x00))
#define FWCFG_SEL   (*(volatile uint16_t *)(FWCFG_BASE + 0x08))
#define FWCFG_DMA   ((volatile uint8_t  *)(FWCFG_BASE + 0x10))

static uint32_t be32(uint32_t v) { return __builtin_bswap32(v); }
static uint64_t be64(uint64_t v) { return __builtin_bswap64(v); }

/* Read a single byte from current fw_cfg position */
static uint8_t fwcfg_read8(void) { return FWCFG_DATA; }

/* Read big-endian u16 */
static uint16_t fwcfg_read_be16(void) {
  uint8_t hi = fwcfg_read8();
  uint8_t lo = fwcfg_read8();
  return (uint16_t)((hi << 8) | lo);
}

/* Read big-endian u32 */
static uint32_t fwcfg_read_be32(void) {
  uint16_t hi = fwcfg_read_be16();
  uint16_t lo = fwcfg_read_be16();
  return ((uint32_t)hi << 16) | lo;
}

/* DMA access struct */
struct __attribute__((packed, aligned(8))) fw_cfg_dma_access {
  uint32_t control;
  uint32_t length;
  uint64_t address;
};

#define FW_CFG_DMA_CTL_ERROR   0x01
#define FW_CFG_DMA_CTL_READ    0x02
#define FW_CFG_DMA_CTL_WRITE   0x10
#define FW_CFG_DMA_CTL_SELECT  0x08
#define ARM_PBW_MAX            (1024u * 1024u)

static uint8_t s_pbw_storage[ARM_PBW_MAX] __attribute__((aligned(8)));
static uint32_t s_pbw_len;

/* ramfb config struct */
struct __attribute__((packed)) ramfb_cfg {
  uint64_t addr;
  uint32_t fourcc;
  uint32_t flags;
  uint32_t width;
  uint32_t height;
  uint32_t stride;
};

/* Pebble display: 144x168 */
#define FB_WIDTH   144
#define FB_HEIGHT  168
#define FB_BPP     4
#define FB_STRIDE  (FB_WIDTH * FB_BPP)
#define FB_SIZE    (FB_STRIDE * FB_HEIGHT)

/* DRM fourcc for XRGB8888 = 'XR24' */
#define DRM_FORMAT_XRGB8888 0x34325258

uint8_t __attribute__((aligned(4096)))
    s_framebuffer[FB_SIZE];

static bool s_enabled = false;
static bool s_updating = false;

static void dbg_u32(uint32_t v) {
  char buf[11];
  int i = 10;
  buf[10] = '\0';
  if (v == 0) {
    dbg("0");
    return;
  }
  while (v > 0 && i > 0) {
    buf[--i] = (char)('0' + (v % 10));
    v /= 10;
  }
  dbg(&buf[i]);
}

/* Find a fw_cfg file. size_out may be NULL. Returns 0 if missing. */
static uint16_t prv_find_file(const char *name, uint32_t *size_out) {
  FWCFG_SEL = __builtin_bswap16(0x0019);

  uint32_t count = fwcfg_read_be32();
  for (uint32_t i = 0; i < count; i++) {
    uint32_t size = fwcfg_read_be32();
    uint16_t select = fwcfg_read_be16();
    uint16_t reserved = fwcfg_read_be16();
    (void)reserved;

    char fname[57];
    for (int j = 0; j < 56; j++) {
      fname[j] = (char)fwcfg_read8();
    }
    fname[56] = '\0';

    if (strcmp(fname, name) == 0) {
      if (size_out) {
        *size_out = size;
      }
      return select;
    }
  }
  return 0;
}

/* Write data to a fw_cfg file via DMA */
static void prv_fwcfg_dma_write(uint16_t selector, const void *data, uint32_t len) {
  volatile struct fw_cfg_dma_access dma;
  dma.control = be32(FW_CFG_DMA_CTL_SELECT | FW_CFG_DMA_CTL_WRITE
                     | ((uint32_t)selector << 16));
  dma.length  = be32(len);
  dma.address = be64((uint64_t)(uintptr_t)data);

  /* Write DMA address (big-endian 64-bit) to fw_cfg DMA register.
   * The high word must be written first — writing the low word triggers DMA. */
  uint64_t dma_addr = (uint64_t)(uintptr_t)&dma;
  volatile uint32_t *dma_hi = (volatile uint32_t *)(FWCFG_BASE + 0x10);
  volatile uint32_t *dma_lo = (volatile uint32_t *)(FWCFG_BASE + 0x14);
  *dma_hi = be32((uint32_t)(dma_addr >> 32));
  *dma_lo = be32((uint32_t)(dma_addr));

  /* Wait for completion — QEMU clears control to 0 when done */
  while (dma.control != 0) {
    __asm volatile("fence" ::: "memory");
  }
}

static bool prv_fwcfg_dma_read(uint16_t selector, void *dst, uint32_t len) {
  volatile struct fw_cfg_dma_access dma;
  dma.control = be32(FW_CFG_DMA_CTL_SELECT | FW_CFG_DMA_CTL_READ | ((uint32_t)selector << 16));
  dma.length = be32(len);
  dma.address = be64((uint64_t)(uintptr_t)dst);

  uint64_t dma_addr = (uint64_t)(uintptr_t)&dma;
  volatile uint32_t *dma_hi = (volatile uint32_t *)(FWCFG_BASE + 0x10);
  volatile uint32_t *dma_lo = (volatile uint32_t *)(FWCFG_BASE + 0x14);
  *dma_hi = be32((uint32_t)(dma_addr >> 32));
  *dma_lo = be32((uint32_t)dma_addr);

  while (dma.control != 0) {
    __asm volatile("fence" ::: "memory");
    if ((be32(dma.control) & FW_CFG_DMA_CTL_ERROR) != 0) {
      return false;
    }
  }
  return true;
}

void qemu_riscv_fwcfg_capture_pbw(void) {
  uint32_t size = 0;
  uint16_t sel = prv_find_file("opt/pebble/pbw", &size);
  if (sel == 0 || size == 0 || size > ARM_PBW_MAX) {
    dbg("[display] opt/pebble/pbw missing or too big\r\n");
    return;
  }

  if (!prv_fwcfg_dma_read(sel, s_pbw_storage, size)) {
    dbg("[display] opt/pebble/pbw dma read failed\r\n");
    return;
  }

  s_pbw_len = size;
  dbg("[display] captured opt/pebble/pbw ");
  dbg_u32(size);
  dbg("\r\n");
}

const uint8_t *qemu_riscv_fwcfg_pbw(size_t *len_out) {
  if (len_out) {
    *len_out = s_pbw_len;
  }
  return s_pbw_len ? s_pbw_storage : NULL;
}

static void prv_setup_ramfb(void) {
  dbg("[display] looking for etc/ramfb...\r\n");

  uint16_t sel = prv_find_file("etc/ramfb", NULL);
  if (sel == 0) {
    dbg("[display] etc/ramfb not found!\r\n");
    return;
  }

  dbg("[display] found ramfb, configuring...\r\n");

  /* Fill framebuffer with white */
  memset(s_framebuffer, 0xFF, FB_SIZE);

  struct ramfb_cfg cfg = {
    .addr   = be64((uint64_t)(uintptr_t)s_framebuffer),
    .fourcc = be32(DRM_FORMAT_XRGB8888),
    .flags  = be32(0),
    .width  = be32(FB_WIDTH),
    .height = be32(FB_HEIGHT),
    .stride = be32(FB_STRIDE),
  };

  prv_fwcfg_dma_write(sel, &cfg, sizeof(cfg));

  dbg("[display] ramfb configured!\r\n");
}

void display_init(void) {
  prv_setup_ramfb();
  qemu_riscv_fwcfg_capture_pbw();
  s_enabled = true;
  s_updating = false;

  /* Draw PebbleOS boot screen directly */
  uint32_t *fb = (uint32_t *)s_framebuffer;
  int w = FB_WIDTH, h = FB_HEIGHT;

  /* White background */
  for (int i = 0; i < w * h; i++) fb[i] = 0xFFFFFFFF;

  /* Black border */
  for (int x = 0; x < w; x++) {
    fb[2*w+x] = 0xFF000000;
    fb[(h-3)*w+x] = 0xFF000000;
  }
  for (int y = 2; y < h-2; y++) {
    fb[y*w+2] = 0xFF000000;
    fb[y*w+w-3] = 0xFF000000;
  }

  /* Draw "P" (Pebble logo) — thick pixel art */
  int ox = 54, oy = 40;
  for (int y = 0; y < 50; y++)
    for (int x = 0; x < 8; x++)
      fb[(oy+y)*w+ox+x] = 0xFF000000;
  for (int x = 8; x < 35; x++)
    for (int y = 0; y < 8; y++)
      fb[(oy+y)*w+ox+x] = 0xFF000000;
  for (int y = 8; y < 25; y++)
    for (int x = 28; x < 35; x++)
      fb[(oy+y)*w+ox+x] = 0xFF000000;
  for (int x = 8; x < 35; x++)
    for (int y = 22; y < 28; y++)
      fb[(oy+y)*w+ox+x] = 0xFF000000;

  /* "PebbleOS" text bar at bottom */
  for (int x = 10; x < w-10; x++)
    for (int y = 130; y < 132; y++)
      fb[y*w+x] = 0xFF000000;
  for (int x = 10; x < w-10; x++)
    for (int y = 148; y < 150; y++)
      fb[y*w+x] = 0xFF000000;

  /* "RISC-V" label using simple horizontal bars */
  const char *text = "RISC-V";
  int tx = 35, ty = 136;
  for (int i = 0; text[i]; i++) {
    /* Draw a 6x10 filled block per character */
    for (int dy = 0; dy < 10; dy++)
      for (int dx = 0; dx < 5; dx++)
        if ((ty+dy) < h && (tx+i*8+dx) < w)
          fb[(ty+dy)*w + tx+i*8+dx] = 0xFF000000;
  }

  dbg("[display] boot screen drawn!\r\n");
}

void display_clear(void) {
  memset(s_framebuffer, 0xFF, FB_SIZE);
}

void display_set_enabled(bool enabled) {
  s_enabled = enabled;
}

void display_set_rotated(bool rotated) {
  (void)rotated;
}

bool display_update_in_progress(void) {
  return s_updating;
}

static int s_update_count = 0;

void display_update(NextRowCallback nrcb, UpdateCompleteCallback uccb) {
  if (!nrcb || !uccb) return;

  s_update_count++;
  if (s_update_count <= 5 || (s_update_count % 100) == 0) {
    dbg("[display] display_update called!\r\n");
  }

  s_updating = true;
  DisplayRow row;

  while (nrcb(&row)) {
    uint32_t *dst = (uint32_t *)(s_framebuffer + row.address * FB_STRIDE);
    for (int x = 0; x < FB_WIDTH; x++) {
      uint8_t byte = ((uint8_t *)row.data)[x / 8];
      uint8_t bit = (byte >> (x & 7)) & 1;
      dst[x] = bit ? 0xFF000000 : 0xFFFFFFFF;
    }
  }

  s_updating = false;
  uccb(true);
}

void display_update_boot_frame(uint8_t *framebuffer) {
  for (int y = 0; y < FB_HEIGHT; y++) {
    uint32_t *dst = (uint32_t *)(s_framebuffer + y * FB_STRIDE);
    for (int x = 0; x < FB_WIDTH; x++) {
      uint8_t pixel = framebuffer[y * FB_WIDTH + x];
      dst[x] = (pixel == 0xFF) ? 0xFFFFFFFF : 0xFF000000;
    }
  }
}
