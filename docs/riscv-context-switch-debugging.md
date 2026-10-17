# RISC-V Context Switch Debugging — ESP32-C3 Port

Full record of the nested-tick crash, its root cause, the three secondary
bugs found during verification, and every fix applied.

---

## 1. The Crash

After porting PebbleOS to ESP32-C3 (rv32imc) and adding mstatus
save/restore to the FreeRTOS context switch, the system crashed on the
very first tick ISR after boot:

```
[evl] tick ISR enabled

*** EXC mcause=00000001
    mepc=000003e8
    mstat=00000000
    sp=3fc854b0
    ra=4206b9ce
    task=KernelMain
```

- `mcause=1` — instruction access fault
- `mepc=0x3e8` = 1000 decimal = `configTICK_RATE_HZ`
- `mstatus=0` — MPP=U-mode, MPIE=0 (wrong for M-mode task)

The CPU tried to execute code at address 0x3e8, which is not a valid
instruction address — it is the tick rate constant.

---

## 2. Instrumentation & Diagnosis

### Phase 1: Where is the restore reading from?

Added a pre-mret check inside `portRESTORE_FROM_SP` that dumps sp, mepc,
mstatus, and frame slots when mepc < 0x42000000 (outside flash region).

Result:
```
!MRET sp=3fc8547c
  mepc=00000000
  mstat=00000000
  fr[31]=00000001
  fr[32]=3fc94000
  tcb=3fc96db0
  tcb[0]=3fc95c68
```

**Key finding:** `sp` at restore time (`3fc8547c`) is inside the ISR stack
(`3fc85120`–`3fc85520`), not a task stack. The restore was reading ISR
stack litter as mepc and mstatus.

### Phase 2: How did sp become an ISR stack address?

Added `g_dbg_entry_sp` (entry sp before frame push) and `g_dbg_mcause`
captures to the ISR save path.

Result:
```
entrySP=3fc85500    (ISR stack, 32 bytes below top)
taskSP=3fc8547c     (entrySP - 132 = frame base, arithmetic correct)
mcause=80000007     (timer interrupt)
```

The save was faithful: it correctly stored `entrySP - 132` into
`ulPortTaskSP`. But `entrySP` itself was already on the ISR stack — the
task was interrupted while already running on the ISR stack.

### Phase 3: Why was the task on the ISR stack?

`addr2line` on `fr[0]` (saved ra) mapped to `vTaskSwitchContext` in
tasks.c, called from `prv_systick_isr` in portASM.S. This is a
two-frame trace: the tick ISR was running `vTaskSwitchContext` on the
ISR stack when a second tick fired.

### Phase 4: How did the second tick fire?

Traced the call chain:

```
tick ISR #1
  → vPortSysTickHandler (on ISR stack)
    → vTaskSwitchContext
      → xTaskGetTickCount          (portGET_RUN_TIME_COUNTER_VALUE)
        → portENTER_CRITICAL       (vTaskEnterCritical → csrc mstatus, 8)
        → read xTickCount
        → portEXIT_CRITICAL        (vTaskExitCritical → csrs mstatus, 8)
                                    ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^
                                    THIS RE-ENABLES MIE ON THE ISR STACK
```

`portTICK_TYPE_IS_ATOMIC` was not defined for the RISC-V port, so
`xTaskGetTickCount` used `portENTER_CRITICAL`/`portEXIT_CRITICAL`.
On ARM Cortex-M, `portENABLE_INTERRUPTS` uses BASEPRI which doesn't
affect the current ISR's nesting. On RISC-V M-mode, `csrs mstatus, 8`
directly sets MIE=1, allowing immediate ISR re-entry.

With the SYSTIMER already re-armed by `prvSetNextTimerInterrupt` (called
at the top of `vPortSysTickHandler`), tick #2 fired instantly.

### Phase 5: How did the wrong sp get restored?

The port used a global variable `ulPortTaskSP` to save the interrupted
task's frame pointer. The no-switch restore path loaded sp from this
global. When tick #2 nested, it overwrote `ulPortTaskSP` with its own
save (an ISR stack address). Tick #2's no-switch restore then loaded
this ISR stack address as sp and read litter as mepc/mstatus.

### Experiment: disabling configCHECK_FOR_STACK_OVERFLOW

Set `configCHECK_FOR_STACK_OVERFLOW=0` to rule out the `memcmp`-based
watermark check as a contributing factor. **Crash was identical** —
confirming the stack overflow check was not the cause.

---

## 3. Root Cause

**Nested tick ISR from raw MIE re-enable in ISR context**, amplified by
a single-source global (`ulPortTaskSP`) with no nesting awareness.

Two traps occurred, not one:
1. Timer interrupt (`mcause=0x80000007`) — tick #2 nesting into tick #1
2. Instruction access fault (`mcause=0x00000001`) — mret to bad mepc

---

## 4. Fixes

### Fix 1: `portTICK_TYPE_IS_ATOMIC 1` (portmacro.h)

```c
#define portTICK_TYPE_IS_ATOMIC 1
```

32-bit ticks are naturally atomic on rv32. This removes
`xTaskGetTickCount`'s critical section — the direct trigger for the
MIE re-enable inside the tick ISR.

### Fix 2: Delete `ulPortTaskSP`, restore from TCB (portASM.S, port.c)

**Before:**
```
prv_systick_isr:
    portSAVE_REGS / portSAVE_EPC
    STORE sp → ulPortTaskSP          ← global, no nesting awareness
    LOAD sp ← ulPortISRStackTop      ← switch to ISR stack
    jal vPortSysTickHandler
    bnez a0, switch_path
    LOAD sp ← ulPortTaskSP           ← reads potentially-corrupted global
    portRESTORE_FROM_SP
switch_path:
    portRESTORE_CONTEXT               ← reads from TCB (always correct)
```

**After:**
```
prv_systick_isr:
    portSAVE_REGS / portSAVE_EPC
    portUPDATE_TCB                    ← writes pxCurrentTCB->pxTopOfStack = sp
    LOAD sp ← ulPortISRStackTop      ← switch to ISR stack
    jal vPortSysTickHandler
    portRESTORE_CONTEXT               ← both paths read from TCB
```

Both switch and no-switch paths now use `portRESTORE_CONTEXT` which
loads sp from `pxCurrentTCB->pxTopOfStack`. No global sp variable
exists that a nested ISR could corrupt. `vPortSysTickHandler` no longer
writes to the TCB — the assembly already did it before switching to
the ISR stack.

### Fix 3: `uxPortISRNesting` + gated yield (portASM.S, portmacro.h, port.c)

**Problem found during verification:** After fixes 1 and 2, the system
booted and ticked without crashing, but `vTaskDelay()` never blocked.

`portYIELD_WITHIN_API` (used by `vTaskDelay`, `xTaskResumeAll`, etc.)
only sets `xPendingYield = 1`. On ARM Cortex-M, this triggers PendSV
which fires on critical section exit. On this RISC-V port, there was
no PendSV equivalent — the flag was only checked in the tick ISR's
no-switch path (now deleted in fix 2). Result: `vTaskDelay` set the
flag, `xTaskResumeAll` returned `xAlreadyYielded = pdTRUE` (preventing
a real yield), and the task continued running.

**Fix:** `portENABLE_INTERRUPTS` now checks `xPendingYield` before
enabling MIE, and calls `vPortYield()` if set and not on ISR stack:

```c
extern volatile uint32_t uxPortISRNesting;
#define portENABLE_INTERRUPTS() do {                         \
    int _yield = 0;                                          \
    if (uxPortISRNesting == 0 && xPendingYield) {            \
        xPendingYield = 0;                                   \
        _yield = 1;                                          \
    }                                                        \
    __asm volatile( "csrs mstatus, 8" );                     \
    if (_yield) vPortYield();                                \
} while(0)
```

The `uxPortISRNesting` counter is incremented in assembly after
switching to the ISR stack and decremented before restoring context.
This prevents `vPortYield` from executing on the ISR stack (which
would write an ISR-stack sp into the TCB via `portUPDATE_TCB`).

Race ordering: the flag is read and cleared while MIE=0 (before
`csrs mstatus, 8`), so a tick cannot steal the flag between check
and clear.

### Fix 4: `portSAVE_RA` forces MPP=M-mode (portASM.S)

**Problem found during verification:** After fix 3, the system crashed
at `xLightMutexLock` during early init:

```
*** EXC mcause=00000001
    mepc=4206a436     (valid flash addr — xLightMutexLock)
    mstat=00000080    (MPIE=1, MIE=0, MPP=0 → U-mode!)
```

`vPortYield` runs in task context where `mstatus.MPP=0` (cleared by
the previous `mret` — this is standard RISC-V behavior). `portSAVE_RA`
saved raw mstatus with MPP=0. When the task was later restored, `mret`
with MPP=0 returned to U-mode. On ESP32-C3, flash (0x42xxxxxx) is not
accessible from U-mode → instruction access fault.

**Fix:** `portSAVE_RA` now ORs in `MSTATUS_MPP_M` (0x1880 = MPIE |
MPP=M-mode) before storing to the frame:

```asm
.macro portSAVE_RA
    STORE   ra, 31 * REGBYTES(sp)       /* slot 31: return address */
    csrr    t0, mstatus
    li      t1, MSTATUS_MPP_M           /* 0x1880 = MPIE | MPP=11 */
    or      t0, t0, t1                  /* force MPP=M, MPIE=1 */
    STORE   t0, 32 * REGBYTES(sp)       /* slot 32: mstatus */
    .endm
```

`portSAVE_EPC` (tick ISR path) is unchanged — hardware sets MPP=3
on trap entry, so the raw csrr value is already correct.

---

## 5. Verification

### Test: `configCHECK_FOR_STACK_OVERFLOW=0`

**Boot:** Clean, no crashes. All init stages complete. Kickstart app
runs its full initialization.

**vTaskDelay(200):**
```
[test] vTaskDelay(200) done
[test] elapsed=000000cb
```
0xCB = 203 ticks. Expected 200. Delta = 3 ticks — normal scheduling
jitter. Proves:
- Tick ISR fires and increments tick count correctly
- Context switch away-and-back works (KernelMain blocked, resumed)
- `portSAVE_RA` / `portRESTORE_FROM_SP` round-trip preserves MPP

**vTaskDelay(1000) tick cadence:**
Output garbled by concurrent USB FIFO writes from Kickstart app (both
tasks write to the same USB Serial/JTAG FIFO without synchronization).
Cannot read the value reliably. The delay did complete (the "all passed"
message printed), and elapsed=0xCB from the 200-tick test shows ticks
fire at approximately the correct 1kHz rate.

### Not yet verified

- `configCHECK_FOR_STACK_OVERFLOW=2` — needs separate flash to isolate
- 1-second tick cadence (needs serialized FIFO access)

---

## 6. Key Lessons

### RISC-V M-mode has no BASEPRI

On ARM Cortex-M, `portENABLE_INTERRUPTS` manipulates BASEPRI, which
controls interrupt priority masking without affecting the current ISR's
execution context. On RISC-V M-mode, `csrs mstatus, 8` directly sets
the global MIE bit — any pending interrupt fires immediately. Code that
was safe on ARM (critical section exit in ISR context) becomes a
re-entry hazard on RISC-V.

### RISC-V M-mode has no PendSV

On ARM, `portYIELD_WITHIN_API` pends PendSV which fires at the right
priority when the critical section exits. On RISC-V M-mode, there is no
deferred-exception mechanism. The yield must be performed explicitly
after the critical section, gated on ISR context to prevent corruption.

### MPP is cleared by mret

After `mret`, hardware clears `mstatus.MPP` to 0. Code running in task
context (between trap returns) has MPP=0 in the live mstatus register.
Any save-and-restore-mstatus path that doesn't force MPP=M-mode will
cause `mret` to return to U-mode on restore. This is correct RISC-V
behavior but a trap for ports that assume mstatus reflects the current
privilege level.

### Single-source globals amplify nesting bugs

`ulPortTaskSP` was a global variable holding one sp value. If two ISR
instances write to it (nesting), the second overwrites the first. The
structural fix — storing directly to the per-task TCB — makes nesting
a non-issue because each task's frame pointer is anchored in its own
TCB, not in a shared global.

### Debug output from ISR context is hazardous

USB Serial/JTAG FIFO writes from ISR context are slow (polling loop per
character). They cause apparent hangs (the system crashes before the
FIFO flushes), produce misleading interleaved output when multiple
tasks/ISRs write concurrently, and can cause ISR stack overflow on
deep call chains. Several debugging iterations were wasted on red
herrings from ISR debug output.

---

## 7. Files Changed

```
portASM.S   — ISR save/restore restructured, portSAVE_RA MPP fix,
               uxPortISRNesting inc/dec, debug instrumentation removed
port.c      — ulPortTaskSP deleted, uxPortISRNesting added,
               prv_pre_mret_dump deleted, vPortSysTickHandler simplified
portmacro.h — portTICK_TYPE_IS_ATOMIC, portENABLE_INTERRUPTS gated yield,
               uxPortISRNesting extern
FreeRTOSConfig.h — configCHECK_FOR_STACK_OVERFLOW=0 (temporary)
```

## 8. Hardware Context

- ESP32-C3-MINI-1U (rv32imc, 160MHz, 400KB SRAM)
- Vectored interrupt mode (mtvec bits[1:0]=01, hardware-forced)
- SYSTIMER TARGET0 mapped to CPU interrupt line 7
- Flash XIP at 0x42xxxxxx, DRAM at 0x3FCxxxxx
- USB Serial/JTAG for debug output (FIFO at 0x60043000)
- MPP bit 12 is WARL (writes accepted, reads 0); bit 11 sticks
