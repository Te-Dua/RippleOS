/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

//! Layout of the context a trap pushes on the interrupted thread's stack,
//! in words. Shared by context.S and arch.c so the two cannot drift.
//!
//! The frame is 32 words rather than the 30 it needs: RISC-V wants the stack
//! 16-byte aligned, and 32 keeps that without a runtime adjustment.
#define CTX_MSTATUS 0
#define CTX_MEPC    1
#define CTX_RA      2   /* x1 */
#define CTX_T0      3   /* x5 */
#define CTX_T1      4
#define CTX_T2      5
#define CTX_S0      6   /* x8, frame pointer */
#define CTX_S1      7
#define CTX_A0      8   /* x10, first argument */
#define CTX_A1      9
#define CTX_A2      10
#define CTX_A3      11
#define CTX_A4      12
#define CTX_A5      13
#define CTX_A6      14
#define CTX_A7      15
#define CTX_S2      16
#define CTX_S3      17
#define CTX_S4      18
#define CTX_S5      19
#define CTX_S6      20
#define CTX_S7      21
#define CTX_S8      22
#define CTX_S9      23
#define CTX_S10     24
#define CTX_S11     25
#define CTX_T3      26
#define CTX_T4      27
#define CTX_T5      28
#define CTX_T6      29
#define CTX_WORDS   32

#define CTX_SIZE (CTX_WORDS * 4)
