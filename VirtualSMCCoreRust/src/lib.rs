//! VirtualSMC's SMC port I/O protocol (pmio.rs, from kern_pmio.cpp) in Rust, with the C ABI of
//! VirtualSMC/kern_vsmc_core.h. `no_std`, no allocation, no globals; the object needs nothing from the kernel
//! except memset/memcpy. `panic=abort` with a trapping panic handler. Tests/PmioDiff.cpp compares it with
//! the C++ it replaced.

// `fuzzing` is set by cargo-fuzz (fuzz/): the crate then links into a std binary and uses its panic handler
#![cfg_attr(not(any(test, fuzzing)), no_std)]

pub mod pmio;

use core::mem::MaybeUninit;
use pmio::Pmio;

#[cfg(not(any(test, fuzzing)))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    // Nothing here should panic. Should one slip in, trap (a kernel panic with a fault address) instead of hanging.
    #[cfg(target_arch = "x86_64")]
    unsafe {
        core::arch::asm!("ud2", options(noreturn))
    }
    #[cfg(not(target_arch = "x86_64"))]
    loop {}
}

// Option<&mut T> has the ABI of a C pointer, with NULL as None.

#[no_mangle]
pub extern "C" fn vsmc_pmio_init(p: Option<&mut MaybeUninit<Pmio>>) {
    // the C++ constructor passes memory that is not initialized yet
    if let Some(p) = p {
        p.write(Pmio::default());
    }
}

#[no_mangle]
pub extern "C" fn vsmc_pmio_write_command(p: Option<&mut Pmio>, c: u8) {
    if let Some(p) = p {
        p.write_command(c);
    }
}

#[no_mangle]
pub extern "C" fn vsmc_pmio_write_data(p: Option<&mut Pmio>, v: u8) -> u32 {
    p.map_or(pmio::REQ_NONE, |p| p.write_data(v))
}

#[no_mangle]
pub extern "C" fn vsmc_pmio_read_data(p: Option<&mut Pmio>) -> u8 {
    p.map_or(0, Pmio::read_data)
}

/// # Safety
/// `value` is NULL or points to `size` readable bytes that do not overlap `p`.
#[no_mangle]
pub unsafe extern "C" fn vsmc_pmio_complete_read(p: Option<&mut Pmio>, result: u8, value: *const u8, size: usize) {
    if let Some(p) = p {
        let value = if value.is_null() || size == 0 { &[][..] } else { unsafe { core::slice::from_raw_parts(value, size) } };
        p.complete_read(result, value);
    }
}

#[no_mangle]
pub extern "C" fn vsmc_pmio_complete_write(p: Option<&mut Pmio>, result: u8) {
    if let Some(p) = p {
        p.complete_write(result);
    }
}

#[no_mangle]
pub extern "C" fn vsmc_pmio_complete_key(p: Option<&mut Pmio>, result: u8, key: u32) {
    if let Some(p) = p {
        p.complete_key(result, key);
    }
}

#[no_mangle]
pub extern "C" fn vsmc_pmio_complete_key_info(p: Option<&mut Pmio>, result: u8, size: u8, ty: u32, attr: u8) {
    if let Some(p) = p {
        p.complete_key_info(result, size, ty, attr);
    }
}

#[no_mangle]
pub extern "C" fn vsmc_pmio_interrupt(p: Option<&mut Pmio>) {
    if let Some(p) = p {
        p.interrupt();
    }
}
