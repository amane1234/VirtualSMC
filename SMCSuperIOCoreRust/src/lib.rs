//! SMCSuperIO's value conversions and fan PWM curve, with the C ABI of Sensors/SMCSuperIO/kern_ssio_core.h.
//! `no_std`, no allocation, no globals; the object needs nothing from the kernel except memset/memcpy.
//! `panic=abort` with a trapping panic handler. Tests/SuperIODiff.cpp compares it with the C++ it replaced.
//! Port I/O (inb/outb) stays in C++: the functions here only turn bytes already read into values.

// `fuzzing` is set by cargo-fuzz: the crate then links into a std binary and uses its panic handler
#![cfg_attr(not(any(test, fuzzing)), no_std)]
#![allow(clippy::missing_safety_doc)]

pub mod curve;
pub mod tach;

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

#[no_mangle]
pub extern "C" fn ssio_fintek_tach(high: u8, low: u8) -> u16 {
    tach::fintek(high, low)
}

#[no_mangle]
pub extern "C" fn ssio_ite_tach8(index: u8, value: u8, divisor_reg: u8) -> u16 {
    tach::ite8(index, value, divisor_reg)
}

#[no_mangle]
pub extern "C" fn ssio_ite_tach16(value: u16) -> u16 {
    tach::ite16(value)
}

#[no_mangle]
pub extern "C" fn ssio_winbond_vrm_voltage(raw: u8, vrm_config: u8) -> f32 {
    tach::winbond_vrm(raw, vrm_config)
}

#[no_mangle]
pub extern "C" fn ssio_ec_generic_tach(val: u16, is_word: u8, inverse: u8, mul: u32, div: u32, dividend: u32) -> u16 {
    tach::ec_generic(val, is_word != 0, inverse != 0, mul, div, dividend)
}

/// bytes: the 5 divisor registers as read; counts, bit0/1/2: `n` entries; rpm: `n` outputs;
/// new_bytes: the 5 divisor registers to be written. n is clamped to 5 (the tables have 5 entries).
#[no_mangle]
pub unsafe extern "C" fn ssio_winbond_tach(
    bytes: *const u8,
    counts: *const u8,
    bit0: *const u8,
    bit1: *const u8,
    bit2: *const u8,
    n: u8,
    rpm: *mut u16,
    new_bytes: *mut u8,
) {
    if bytes.is_null() || counts.is_null() || bit0.is_null() || bit1.is_null() || bit2.is_null() || rpm.is_null() || new_bytes.is_null() {
        return;
    }
    let n = (n as usize).min(5);
    let old = core::slice::from_raw_parts(bytes, 5);
    let counts = core::slice::from_raw_parts(counts, n);
    let (b0, b1, b2) = (core::slice::from_raw_parts(bit0, n), core::slice::from_raw_parts(bit1, n), core::slice::from_raw_parts(bit2, n));
    let rpm = core::slice::from_raw_parts_mut(rpm, n);
    let new_bytes = core::slice::from_raw_parts_mut(new_bytes, 5);
    tach::winbond(old, counts, b0, b1, b2, rpm, new_bytes);
}

#[no_mangle]
pub unsafe extern "C" fn ssio_curve_reset(curve: *mut u16) {
    if let Some(c) = curve.cast::<[u16; 256]>().as_mut() {
        curve::reset(c);
    }
}

/// str: `len` bytes, read up to the first NUL. Returns whether a (rpm,pwm) point was found.
#[no_mangle]
pub unsafe extern "C" fn ssio_curve_parse(curve: *mut u16, str: *const u8, len: usize) -> bool {
    let (Some(c), false) = (curve.cast::<[u16; 256]>().as_mut(), str.is_null()) else { return false };
    curve::parse(c, core::slice::from_raw_parts(str, len))
}

#[no_mangle]
pub unsafe extern "C" fn ssio_curve_compute(curve: *mut u16) {
    if let Some(c) = curve.cast::<[u16; 256]>().as_mut() {
        curve::compute(c);
    }
}

#[no_mangle]
pub unsafe extern "C" fn ssio_curve_min(curve: *const u16) -> u16 {
    curve.cast::<[u16; 256]>().as_ref().map_or(0, curve::min)
}

#[no_mangle]
pub unsafe extern "C" fn ssio_curve_max(curve: *const u16) -> u16 {
    curve.cast::<[u16; 256]>().as_ref().map_or(0, curve::max)
}

#[no_mangle]
pub unsafe extern "C" fn ssio_curve_value(curve: *const u16, rpm: u16) -> u8 {
    curve.cast::<[u16; 256]>().as_ref().map_or(255, |c| curve::value(c, rpm))
}
