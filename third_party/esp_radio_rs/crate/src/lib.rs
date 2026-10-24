#![no_std]
//! Staticlib shim: exposes esp-radio's BLE controller to PebbleOS over a C API.

mod rtos;

use core::panic::PanicInfo;
use core::task::{Context, Poll, RawWaker, RawWakerVTable, Waker};

use esp_radio::ble::controller::BleConnector;

unsafe extern "C" {
    fn pebble_rust_panic_at(file: *const u8, file_len: usize, line: u32) -> !;
    /// PebbleOS kernel heap. esp-radio allocates from our heap, not its own.
    fn kernel_malloc(size: usize) -> *mut u8;
    fn kernel_free(ptr: *mut u8);
}

/// Rust's global allocator, backed by the PebbleOS kernel heap. kernel_malloc
/// guarantees at least 8-byte alignment; anything stricter is satisfied by
/// over-allocating and stashing the shift in the four bytes before the block.
struct PebbleHeap;

unsafe impl core::alloc::GlobalAlloc for PebbleHeap {
    unsafe fn alloc(&self, layout: core::alloc::Layout) -> *mut u8 {
        unsafe {
            if layout.align() <= 8 {
                return kernel_malloc(layout.size());
            }
            let extra = layout.align().max(4);
            let raw = kernel_malloc(layout.size() + extra);
            if raw.is_null() {
                return raw;
            }
            let shifted = raw.wrapping_add(4);
            let off = shifted.align_offset(layout.align());
            let data = shifted.wrapping_add(off);
            data.wrapping_sub(4).cast::<usize>().write(off + 4);
            data
        }
    }

    unsafe fn dealloc(&self, ptr: *mut u8, layout: core::alloc::Layout) {
        unsafe {
            if layout.align() <= 8 {
                kernel_free(ptr);
            } else {
                let shift = ptr.wrapping_sub(4).cast::<usize>().read();
                kernel_free(ptr.wrapping_sub(shift));
            }
        }
    }
}

#[global_allocator]
static ALLOCATOR: PebbleHeap = PebbleHeap;

/// Fixed buffer so the panic text reaches the PebbleOS log; a bare location is
/// not enough because most of esp-radio's panics are attributed to macro sites.
struct PanicBuf {
    data: [u8; 160],
    len: usize,
}

impl core::fmt::Write for PanicBuf {
    fn write_str(&mut self, s: &str) -> core::fmt::Result {
        for b in s.as_bytes() {
            if self.len < self.data.len() {
                self.data[self.len] = *b;
                self.len += 1;
            }
        }
        Ok(())
    }
}

#[panic_handler]
fn panic(info: &PanicInfo) -> ! {
    use core::fmt::Write;
    let mut buf = PanicBuf {
        data: [0; 160],
        len: 0,
    };
    // The record keeps 63 bytes, so the file goes first and only by its name.
    if let Some(loc) = info.location() {
        let file = loc.file().rsplit('/').next().unwrap_or("");
        let _ = write!(buf, "{}: ", file);
    }
    let _ = write!(buf, "{}", info.message());
    let line = info.location().map_or(0, |l| l.line());
    unsafe { pebble_rust_panic_at(buf.data.as_ptr(), buf.len, line) }
}

static mut CONNECTOR: Option<BleConnector<'static>> = None;

/// Bring the BLE controller up. Returns 0 on success.
#[unsafe(no_mangle)]
pub extern "C" fn pebble_ble_rs_init() -> i32 {
    // esp-radio refuses to start below 80 MHz, and esp-hal reports the CPU
    // clock from a cache that only esp_hal::init() populates -- it is not read
    // back from hardware. So init() has to run; it asks for the 160 MHz
    // PebbleOS is already using.
    let p = esp_hal::init(esp_hal::Config::default().with_cpu_clock(esp_hal::clock::CpuClock::max()));
    match BleConnector::new(p.BT, Default::default()) {
        Ok(c) => {
            unsafe { CONNECTOR = Some(c) };
            0
        }
        Err(_) => -1,
    }
}

/// Send one HCI packet. Returns 0 on success.
#[unsafe(no_mangle)]
pub extern "C" fn pebble_ble_rs_hci_write(buf: *const u8, len: usize) -> i32 {
    let slice = unsafe { core::slice::from_raw_parts(buf, len) };
    match unsafe { (&mut *core::ptr::addr_of_mut!(CONNECTOR)).as_mut() } {
        Some(c) => match c.write(slice) {
            Ok(_) => 0,
            Err(_) => -1,
        },
        None => -1,
    }
}

static mut RX_NOTIFY: Option<extern "C" fn()> = None;

fn rx_notify() {
    if let Some(cb) = unsafe { RX_NOTIFY } {
        cb();
    }
}

static RX_WAKER_VTABLE: RawWakerVTable = RawWakerVTable::new(
    |_| RawWaker::new(core::ptr::null(), &RX_WAKER_VTABLE),
    |_| rx_notify(),
    |_| rx_notify(),
    |_| {},
);

/// Register the function called when the controller has an HCI packet ready.
/// It runs in whichever context queued the packet, so it must only signal.
#[unsafe(no_mangle)]
pub extern "C" fn pebble_ble_rs_hci_set_rx_notify(cb: extern "C" fn()) {
    unsafe { RX_NOTIFY = Some(cb) };
}

/// Read one HCI packet. Returns bytes written, 0 if none pending. A 0 arms the
/// rx notify for the next packet.
#[unsafe(no_mangle)]
pub extern "C" fn pebble_ble_rs_hci_read(buf: *mut u8, len: usize) -> usize {
    let slice = unsafe { core::slice::from_raw_parts_mut(buf, len) };
    match unsafe { (&mut *core::ptr::addr_of_mut!(CONNECTOR)).as_mut() } {
        Some(c) => {
            let waker = unsafe { Waker::from_raw(RawWaker::new(core::ptr::null(), &RX_WAKER_VTABLE)) };
            match c.poll_next(&mut Context::from_waker(&waker), slice) {
                Poll::Ready(n) => n,
                Poll::Pending => 0,
            }
        }
        None => 0,
    }
}
