//! Lock-free shared-PSRAM slot (`ShmSlot<T>`) for multi-core BK7258 handover
//! (CPU0 <-> CPU2 telemetry/status).

use core::marker::PhantomData;
use core::ptr;

#[cfg(feature = "bk7258")]
use core::ffi::c_void;

/// Typed view over a fixed shared-memory address (e.g. `0x606FF000` in PSRAM).
pub struct ShmSlot<T: Copy> {
    addr: usize,
    _marker: PhantomData<*mut T>,
}

impl<T: Copy> ShmSlot<T> {
    /// Creates a handle to a shared-memory slot at `addr`.
    ///
    /// # Safety
    /// Caller must ensure `addr` is properly aligned for `T`, mapped in the
    /// current core's MPU, and does not overlap any heap or DMA buffer.
    pub const unsafe fn at(addr: usize) -> Self {
        Self {
            addr,
            _marker: PhantomData,
        }
    }

    pub const fn addr(&self) -> usize {
        self.addr
    }

    /// Reads a snapshot of `T` from shared memory (flushing D-cache on BK7258).
    pub fn read(&self) -> T {
        #[cfg(feature = "bk7258")]
        unsafe {
            crate::ffi::bk7258_pocket_dcache_flush(
                self.addr as *mut c_void,
                core::mem::size_of::<T>(),
            );
        }
        unsafe { ptr::read_volatile(self.addr as *const T) }
    }

    /// Writes `value` into shared memory (flushing D-cache on BK7258).
    pub fn write(&self, value: &T) {
        unsafe {
            ptr::write_volatile(self.addr as *mut T, *value);
        }
        #[cfg(feature = "bk7258")]
        unsafe {
            crate::ffi::bk7258_pocket_dcache_flush(
                self.addr as *mut c_void,
                core::mem::size_of::<T>(),
            );
        }
    }
}
