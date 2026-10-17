//! esp-radio scheduler driver backed by PebbleOS's FreeRTOS.
//!
//! esp-radio-rtos-driver exists exactly for this: it abstracts the capabilities
//! of FreeRTOS so the scheduler can be supplied by the host platform. PebbleOS
//! is FreeRTOS, so every hook below is a direct mapping.
//!
//! Two PebbleOS-specific constraints shape this:
//!   * configUSE_MUTEXES is 0, so mutexes are emulated with binary counting
//!     semaphores -- the same thing the existing C OSI shim does.
//!   * Both thread-local storage slots are taken by the syscall mechanism, so
//!     the per-thread semaphore lives in a small table here instead.

use core::ffi::{c_char, c_void};

use esp_radio_rtos_driver::{
    queue::{QueueImplementation, QueuePtr},
    register_queue_implementation,
    register_scheduler_implementation,
    register_semaphore_implementation,
    semaphore::{SemaphoreImplementation, SemaphoreKind, SemaphorePtr},
    SchedulerImplementation,
    ThreadPtr,
};

const TICK_RATE_HZ: u64 = 1000;
const PORT_MAX_DELAY: u32 = 0xFFFF_FFFF;
const QUEUE_SEND_TO_BACK: i32 = 0;
const QUEUE_SEND_TO_FRONT: i32 = 1;
const QUEUE_TYPE_BASE: u8 = 0;

unsafe extern "C" {
    /// PebbleOS carries a FreeRTOS v8-era kernel, where xTaskCreate is a macro
    /// over this and the queue receive helpers are macros over
    /// xQueueGenericReceive.
    fn xTaskGenericCreate(
        code: extern "C" fn(*mut c_void),
        name: *const c_char,
        stack_words: u16,
        param: *mut c_void,
        prio: u32,
        out: *mut *mut c_void,
        stack_buffer: *mut c_void,
        regions: *const c_void,
    ) -> i32;
    fn vTaskDelete(task: *mut c_void);
    fn xTaskGetCurrentTaskHandle() -> *mut c_void;
    fn uxTaskPriorityGet(task: *mut c_void) -> u32;
    fn vTaskPrioritySet(task: *mut c_void, prio: u32);
    fn vTaskDelay(ticks: u32);
    fn vPortYield();
    /// portYIELD_FROM_ISR() sets this; it must not call vPortYield(), which
    /// forces a context switch from inside the interrupt.
    static mut xPendingYield: i32;

    fn xQueueGenericCreate(len: u32, item_size: u32, kind: u8) -> *mut c_void;
    fn xQueueGenericSend(q: *mut c_void, item: *const c_void, ticks: u32, pos: i32) -> i32;
    fn xQueueGenericSendFromISR(
        q: *mut c_void,
        item: *const c_void,
        woken: *mut i32,
        pos: i32,
    ) -> i32;
    fn xQueueGenericReceive(
        q: *mut c_void,
        buf: *mut c_void,
        ticks: u32,
        just_peeking: i32,
    ) -> i32;
    fn xQueueReceiveFromISR(q: *mut c_void, buf: *mut c_void, woken: *mut i32) -> i32;
    fn vQueueDelete(q: *mut c_void);
    fn uxQueueMessagesWaiting(q: *mut c_void) -> u32;
    fn xQueueCreateCountingSemaphore(max: u32, initial: u32) -> *mut c_void;
    fn xQueueGiveFromISR(q: *mut c_void, woken: *mut i32) -> i32;

    // PebbleOS's own timer service, used for esp_rtos_timer_* below.
    fn new_timer_create() -> u32;
    fn new_timer_start(
        timer: u32,
        timeout_ms: u32,
        cb: unsafe extern "C" fn(*mut c_void),
        cb_data: *mut c_void,
        flags: u32,
    ) -> bool;
    fn new_timer_stop(timer: u32) -> bool;
    fn new_timer_scheduled(timer: u32, expire_ms: *mut u32) -> bool;
    fn new_timer_delete(timer: u32);

    // The glue's allocators, which route to the kernel heap.
    fn malloc_internal(size: usize) -> *mut c_void;
    fn free_internal(ptr: *mut c_void);
}

/// SYSTIMER unit 0, free running at 16 MHz. Same source the RTC driver uses.
fn now_us() -> u64 {
    const BASE: usize = 0x6002_3000;
    unsafe {
        let op = BASE as *mut u32;
        op.write_volatile(1 << 30);
        for _ in 0..1000 {
            if (op.read_volatile() & (1 << 29)) != 0 {
                break;
            }
        }
        let hi = ((BASE + 0x40) as *const u32).read_volatile() as u64;
        let lo = ((BASE + 0x44) as *const u32).read_volatile() as u64;
        ((hi << 32) | lo) / 16
    }
}

fn us_to_ticks(us: u32) -> u32 {
    let ticks = (us as u64 * TICK_RATE_HZ).div_ceil(1_000_000);
    ticks.max(1) as u32
}

fn timeout_ticks(timeout_us: Option<u32>) -> u32 {
    match timeout_us {
        None => PORT_MAX_DELAY,
        Some(0) => 0,
        Some(us) => us_to_ticks(us),
    }
}

fn deadline_ticks(deadline: Option<u64>) -> u32 {
    match deadline {
        None => PORT_MAX_DELAY,
        Some(target) => {
            let now = now_us();
            if target <= now {
                0
            } else {
                us_to_ticks((target - now).min(u32::MAX as u64) as u32)
            }
        }
    }
}

/// Per-thread semaphore slots. Only the handful of tasks esp-radio creates ever
/// reach this, so a small table is cheaper than growing FreeRTOS's TLS array.
const MAX_THREAD_SEMAPHORES: usize = 8;
static mut THREAD_SEMAPHORES: [(*mut c_void, *mut c_void); MAX_THREAD_SEMAPHORES] =
    [(core::ptr::null_mut(), core::ptr::null_mut()); MAX_THREAD_SEMAPHORES];

struct Scheduler;

impl SchedulerImplementation for Scheduler {
    fn initialized(&self) -> bool {
        true
    }

    fn yield_task(&self) {
        unsafe { vPortYield() }
    }

    fn yield_task_from_isr(&self) {
        // Requesting a switch, not performing one: this port's
        // portYIELD_FROM_ISR() only raises xPendingYield, and the trap exit
        // path acts on it. Calling vPortYield() here switches context inside
        // an interrupt and corrupts the task that gets resumed.
        unsafe { xPendingYield = 1 };
    }

    fn current_task(&self) -> ThreadPtr {
        let h = unsafe { xTaskGetCurrentTaskHandle() };
        ThreadPtr::new(h.cast()).unwrap()
    }

    fn max_task_priority(&self) -> u32 {
        // configMAX_PRIORITIES is 5; the top slot is reserved for the tick-rate
        // sensitive work already in the system.
        4
    }

    fn task_create(
        &self,
        name: &str,
        task: extern "C" fn(*mut c_void),
        param: *mut c_void,
        priority: u32,
        _core_id: Option<u32>,
        task_stack_size: usize,
    ) -> ThreadPtr {
        let mut buf = [0u8; 16];
        let n = name.len().min(15);
        buf[..n].copy_from_slice(&name.as_bytes()[..n]);

        let mut handle: *mut c_void = core::ptr::null_mut();
        // Registered below with its thread semaphore already created, so the
        // interrupt path never has to allocate one.
        // Always run the controller's tasks at the top of PebbleOS's five
        // priority levels. esp-radio's send path busy-waits for the controller
        // without yielding, so anything below the caller's priority deadlocks;
        // ESP-IDF likewise pins it near the top of its 25 levels.
        let _ = priority;
        let prio = self.max_task_priority();
        unsafe {
            xTaskGenericCreate(
                task,
                buf.as_ptr().cast(),
                (task_stack_size / core::mem::size_of::<usize>()) as u16,
                param,
                prio,
                &mut handle,
                core::ptr::null_mut(),
                core::ptr::null(),
            );
        }
        // Pre-create this task's thread semaphore. Allocating one lazily is
        // fine from a task but illegal from an interrupt, and the controller
        // reaches this hook from its ISR.
        unsafe {
            let sem = xQueueCreateCountingSemaphore(1, 0);
            let table = &mut *core::ptr::addr_of_mut!(THREAD_SEMAPHORES);
            for slot in table.iter_mut() {
                if slot.0.is_null() {
                    *slot = (handle, sem);
                    break;
                }
            }
        }

        ThreadPtr::new(handle.cast()).unwrap()
    }

    fn schedule_task_deletion(&self, task_handle: Option<ThreadPtr>) {
        // None means the caller, which is what vTaskDelete(NULL) deletes --
        // but the slot has to be found by handle, so resolve it either way.
        let owner: *mut c_void = match task_handle {
            Some(t) => t.as_ptr().cast(),
            None => unsafe { xTaskGetCurrentTaskHandle() },
        };

        // Release this task's thread semaphore before the task goes away.
        // Without it the slot was held forever: nothing ever cleared an entry,
        // so a table that is only eight deep filled up as esp-radio's tasks
        // came and went, and current_task_thread_semaphore() then handed out a
        // fresh semaphore on every call. That breaks the one invariant it has
        // -- one semaphore per thread, for the lifetime of the thread -- so a
        // thread waited on one semaphore while its wakeup went to another, and
        // blocked forever.
        unsafe {
            let table = &mut *core::ptr::addr_of_mut!(THREAD_SEMAPHORES);
            for slot in table.iter_mut() {
                if slot.0 == owner {
                    vQueueDelete(slot.1);
                    *slot = (core::ptr::null_mut(), core::ptr::null_mut());
                    break;
                }
            }
        }

        let h = task_handle.map_or(core::ptr::null_mut(), |t| t.as_ptr().cast());
        unsafe { vTaskDelete(h) }
    }

    fn current_task_thread_semaphore(&self) -> SemaphorePtr {
        let task = unsafe { xTaskGetCurrentTaskHandle() };
        unsafe {
            let table = &mut *core::ptr::addr_of_mut!(THREAD_SEMAPHORES);
            for slot in table.iter_mut() {
                if slot.0 == task {
                    return SemaphorePtr::new(slot.1.cast()).unwrap();
                }
            }

            let free = table.iter_mut().find(|slot| slot.0.is_null());
            // Deliberately loud. Returning an uncached semaphore here is worse
            // than stopping: it satisfies the call and then hangs the radio
            // somewhere else entirely, with nothing to point at.
            let free = free.expect("thread semaphore table full");

            let sem = xQueueCreateCountingSemaphore(1, 0);
            *free = (task, sem);
            SemaphorePtr::new(sem.cast()).unwrap()
        }
    }

    unsafe fn task_priority(&self, task: ThreadPtr) -> u32 {
        unsafe { uxTaskPriorityGet(task.as_ptr().cast()) }
    }

    unsafe fn set_task_priority(&self, task: ThreadPtr, priority: u32) {
        unsafe { vTaskPrioritySet(task.as_ptr().cast(), priority.min(4)) }
    }

    fn usleep(&self, us: u32) {
        unsafe { vTaskDelay(us_to_ticks(us)) }
    }

    fn usleep_until(&self, target: u64) {
        let now = now_us();
        if target > now {
            self.usleep((target - now).min(u32::MAX as u64) as u32);
        }
    }

    fn now(&self) -> u64 {
        now_us()
    }
}

struct Semaphore;

impl SemaphoreImplementation for Semaphore {
    fn create(kind: SemaphoreKind) -> SemaphorePtr {
        // configUSE_MUTEXES is 0 in PebbleOS, so both mutex flavours become
        // binary counting semaphores, matching the existing C OSI shim.
        let sem = unsafe {
            match kind {
                SemaphoreKind::Counting { max, initial } => {
                    xQueueCreateCountingSemaphore(max, initial)
                }
                SemaphoreKind::Mutex | SemaphoreKind::RecursiveMutex => {
                    xQueueCreateCountingSemaphore(1, 1)
                }
            }
        };
        SemaphorePtr::new(sem.cast()).unwrap()
    }

    unsafe fn delete(semaphore: SemaphorePtr) {
        unsafe { vQueueDelete(semaphore.as_ptr().cast()) }
    }

    unsafe fn take(semaphore: SemaphorePtr, timeout_us: Option<u32>) -> bool {
        unsafe {
            xQueueGenericReceive(
                semaphore.as_ptr().cast(),
                core::ptr::null_mut(),
                timeout_ticks(timeout_us),
                0,
            ) == 1
        }
    }

    unsafe fn take_with_deadline(semaphore: SemaphorePtr, deadline_instant: Option<u64>) -> bool {
        unsafe {
            xQueueGenericReceive(
                semaphore.as_ptr().cast(),
                core::ptr::null_mut(),
                deadline_ticks(deadline_instant),
                0,
            ) == 1
        }
    }

    unsafe fn give(semaphore: SemaphorePtr) -> bool {
        unsafe {
            xQueueGenericSend(
                semaphore.as_ptr().cast(),
                core::ptr::null(),
                0,
                QUEUE_SEND_TO_BACK,
            ) == 1
        }
    }

    unsafe fn try_give_from_isr(
        semaphore: SemaphorePtr,
        higher_prio_task_waken: Option<&mut bool>,
    ) -> bool {
        let mut woken: i32 = 0;
        let ok = unsafe { xQueueGiveFromISR(semaphore.as_ptr().cast(), &mut woken) == 1 };
        if let Some(flag) = higher_prio_task_waken {
            *flag = woken != 0;
        }
        ok
    }

    unsafe fn current_count(semaphore: SemaphorePtr) -> u32 {
        unsafe { uxQueueMessagesWaiting(semaphore.as_ptr().cast()) }
    }

    unsafe fn try_take(semaphore: SemaphorePtr) -> bool {
        unsafe { xQueueGenericReceive(semaphore.as_ptr().cast(), core::ptr::null_mut(), 0, 0) == 1 }
    }

    unsafe fn try_take_from_isr(
        semaphore: SemaphorePtr,
        higher_prio_task_waken: Option<&mut bool>,
    ) -> bool {
        let mut woken: i32 = 0;
        let ok = unsafe {
            xQueueReceiveFromISR(semaphore.as_ptr().cast(), core::ptr::null_mut(), &mut woken) == 1
        };
        if let Some(flag) = higher_prio_task_waken {
            *flag = woken != 0;
        }
        ok
    }
}

struct Queue;

impl QueueImplementation for Queue {
    fn create(capacity: usize, item_size: usize) -> QueuePtr {
        let q = unsafe { xQueueGenericCreate(capacity as u32, item_size as u32, QUEUE_TYPE_BASE) };
        QueuePtr::new(q.cast()).unwrap()
    }

    unsafe fn delete(queue: QueuePtr) {
        unsafe { vQueueDelete(queue.as_ptr().cast()) }
    }

    unsafe fn send_to_front(queue: QueuePtr, item: *const u8, timeout_us: Option<u32>) -> bool {
        unsafe {
            xQueueGenericSend(
                queue.as_ptr().cast(),
                item.cast(),
                timeout_ticks(timeout_us),
                QUEUE_SEND_TO_FRONT,
            ) == 1
        }
    }

    unsafe fn send_to_front_with_deadline(
        queue: QueuePtr,
        item: *const u8,
        deadline_instant: Option<u64>,
    ) -> bool {
        unsafe {
            xQueueGenericSend(
                queue.as_ptr().cast(),
                item.cast(),
                deadline_ticks(deadline_instant),
                QUEUE_SEND_TO_FRONT,
            ) == 1
        }
    }

    unsafe fn send_to_back(queue: QueuePtr, item: *const u8, timeout_us: Option<u32>) -> bool {
        unsafe {
            xQueueGenericSend(
                queue.as_ptr().cast(),
                item.cast(),
                timeout_ticks(timeout_us),
                QUEUE_SEND_TO_BACK,
            ) == 1
        }
    }

    unsafe fn send_to_back_with_deadline(
        queue: QueuePtr,
        item: *const u8,
        deadline_instant: Option<u64>,
    ) -> bool {
        unsafe {
            xQueueGenericSend(
                queue.as_ptr().cast(),
                item.cast(),
                deadline_ticks(deadline_instant),
                QUEUE_SEND_TO_BACK,
            ) == 1
        }
    }

    unsafe fn try_send_to_back_from_isr(
        queue: QueuePtr,
        item: *const u8,
        higher_prio_task_waken: Option<&mut bool>,
    ) -> bool {
        let mut woken: i32 = 0;
        let ok = unsafe {
            xQueueGenericSendFromISR(
                queue.as_ptr().cast(),
                item.cast(),
                &mut woken,
                QUEUE_SEND_TO_BACK,
            ) == 1
        };
        if let Some(flag) = higher_prio_task_waken {
            *flag = woken != 0;
        }
        ok
    }

    unsafe fn receive(queue: QueuePtr, item: *mut u8, timeout_us: Option<u32>) -> bool {
        unsafe {
            xQueueGenericReceive(
                queue.as_ptr().cast(),
                item.cast(),
                timeout_ticks(timeout_us),
                0,
            ) == 1
        }
    }

    unsafe fn receive_with_deadline(
        queue: QueuePtr,
        item: *mut u8,
        deadline_instant: Option<u64>,
    ) -> bool {
        unsafe {
            xQueueGenericReceive(
                queue.as_ptr().cast(),
                item.cast(),
                deadline_ticks(deadline_instant),
                0,
            ) == 1
        }
    }

    unsafe fn try_receive_from_isr(
        queue: QueuePtr,
        item: *mut u8,
        higher_prio_task_waken: Option<&mut bool>,
    ) -> bool {
        let mut woken: i32 = 0;
        let ok =
            unsafe { xQueueReceiveFromISR(queue.as_ptr().cast(), item.cast(), &mut woken) == 1 };
        if let Some(flag) = higher_prio_task_waken {
            *flag = woken != 0;
        }
        ok
    }

    unsafe fn remove(_queue: QueuePtr, _item: *const u8) {
        // FreeRTOS has no "remove one specific item"; esp-radio only uses this
        // for timer cancellation paths we do not exercise.
    }

    fn messages_waiting(queue: QueuePtr) -> usize {
        unsafe { uxQueueMessagesWaiting(queue.as_ptr().cast()) as usize }
    }
}

register_scheduler_implementation!(static SCHEDULER: Scheduler = Scheduler {});
register_semaphore_implementation!(Semaphore);
register_queue_implementation!(Queue);

/// Timers for esp-radio, over PebbleOS's timer service.
///
/// The driver crate ships CompatTimer for this, and it does not work here: it
/// guards its queue with esp-sync's NonReentrantMutex, which this port takes
/// recursively and which then panics with "lock is not reentrant"
/// (esp-sync/src/lib.rs:449), resetting the watch in a loop. Rather than
/// unpick that, do what the scheduler, queue and semaphore implementations
/// above already do and sit directly on the kernel's own primitive.
///
/// esp-radio hands out an opaque TimerPtr, so each timer is a boxed record
/// holding the PebbleOS timer id alongside the callback to run. The record is
/// leaked deliberately on create and freed on delete, which is the lifetime
/// the trait describes.
#[cfg(feature = "esp32c6")]
mod timer_impl {
    use core::ffi::c_void;
    use core::ptr::NonNull;

    use esp_radio_rtos_driver::{
        register_timer_implementation,
        timer::{TimerImplementation, TimerPtr},
    };

    use super::{
        free_internal, malloc_internal, new_timer_create, new_timer_delete, new_timer_scheduled,
        new_timer_start, new_timer_stop,
    };

    const TIMER_START_FLAG_REPEATING: u32 = 0x01;
    const TIMER_INVALID_ID: u32 = 0;

    struct Timer {
        id: u32,
        function: unsafe extern "C" fn(*mut c_void),
        data: *mut c_void,
    }

    /// Trampoline: PebbleOS passes our record as the callback data, so unpack
    /// it and call what esp-radio actually registered.
    unsafe extern "C" fn prv_trampoline(arg: *mut c_void) {
        let timer = unsafe { &*(arg as *const Timer) };
        unsafe { (timer.function)(timer.data) };
    }

    pub struct PebbleTimer;

    impl TimerImplementation for PebbleTimer {
        fn create(function: unsafe extern "C" fn(*mut c_void), data: *mut c_void) -> TimerPtr {
            let raw = unsafe { malloc_internal(core::mem::size_of::<Timer>()) } as *mut Timer;
            // The allocators croak rather than return null, so a null here is
            // not a case to handle -- but do not write through one if it ever
            // becomes possible.
            assert!(!raw.is_null(), "timer alloc");

            let id = unsafe { new_timer_create() };
            assert!(id != TIMER_INVALID_ID, "timer pool exhausted");

            unsafe { raw.write(Timer { id, function, data }) };
            NonNull::new(raw as *mut ()).unwrap()
        }

        unsafe fn delete(timer: TimerPtr) {
            let raw = timer.as_ptr() as *mut Timer;
            unsafe { new_timer_delete((*raw).id) };
            unsafe { free_internal(raw as *mut c_void) };
        }

        unsafe fn arm(timer: TimerPtr, timeout: u64, periodic: bool) {
            let raw = timer.as_ptr() as *mut Timer;
            // esp-radio counts microseconds, new_timer milliseconds. Round up
            // and never arm for zero: a zero-timeout timer fires immediately
            // and forever when periodic.
            let ms = ((timeout + 999) / 1000).max(1);
            let ms = if ms > u32::MAX as u64 { u32::MAX } else { ms as u32 };
            let flags = if periodic { TIMER_START_FLAG_REPEATING } else { 0 };
            unsafe {
                new_timer_start((*raw).id, ms, prv_trampoline, raw as *mut c_void, flags);
            }
        }

        unsafe fn is_active(timer: TimerPtr) -> bool {
            let raw = timer.as_ptr() as *mut Timer;
            unsafe { new_timer_scheduled((*raw).id, core::ptr::null_mut()) }
        }

        unsafe fn disarm(timer: TimerPtr) {
            let raw = timer.as_ptr() as *mut Timer;
            unsafe { new_timer_stop((*raw).id) };
        }
    }

    register_timer_implementation!(PebbleTimer);
}

