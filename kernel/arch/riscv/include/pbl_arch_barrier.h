/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#define arch_mb()  __asm__ volatile("fence rw, rw" ::: "memory")
#define arch_rmb() __asm__ volatile("fence r, r" ::: "memory")
#define arch_wmb() __asm__ volatile("fence w, w" ::: "memory")
