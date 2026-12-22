//! SMCSuperIO's value conversions and fan PWM curve, with the C ABI of Sensors/SMCSuperIO/kern_ssio_core.h.
//! `no_std`, no allocation, no globals; the object needs nothing from the kernel except memset/memcpy.
//! `panic=abort` with a trapping panic handler. Tests/SuperIODiff.cpp compares it with the C++ it replaced.
//! Port I/O (inb/outb) stays in C++: the functions here only turn bytes already read into values.

// `fuzzing` is set by cargo-fuzz: the crate then links into a std binary and uses its panic handler
#![cfg_attr(not(any(test, fuzzing)), no_std)]

pub mod curve;
pub mod tach;

use curve::Curve;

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

// Option<&T> and Option<&mut T> have the ABI of a C pointer, with NULL as None.

/// bytes: the 5 divisor registers as read; counts, bit0/1/2: one entry per fan; rpm: the outputs;
/// new_bytes: the 5 divisor registers to be written. Every array has 5 entries; only the first n fans are used.
#[no_mangle]
pub extern "C" fn ssio_winbond_tach(
    bytes: Option<&[u8; 5]>,
    counts: Option<&[u8; 5]>,
    bit0: Option<&[u8; 5]>,
    bit1: Option<&[u8; 5]>,
    bit2: Option<&[u8; 5]>,
    n: u8,
    rpm: Option<&mut [u16; 5]>,
    new_bytes: Option<&mut [u8; 5]>,
) {
    let (Some(old), Some(counts), Some(b0), Some(b1), Some(b2), Some(rpm), Some(new_bytes)) = (bytes, counts, bit0, bit1, bit2, rpm, new_bytes)
    else {
        return;
    };
    let n = (n as usize).min(5);
    tach::winbond(old, &counts[..n], &b0[..n], &b1[..n], &b2[..n], &mut rpm[..n], new_bytes);
}

#[no_mangle]
pub extern "C" fn ssio_curve_reset(curve: Option<&mut Curve>) {
    if let Some(c) = curve {
        curve::reset(c);
    }
}

/// str: `len` bytes, read up to the first NUL. Returns whether a (rpm,pwm) point was found.
///
/// # Safety
/// `str` is NULL or points to `len` readable bytes that do not overlap `curve`.
#[no_mangle]
pub unsafe extern "C" fn ssio_curve_parse(curve: Option<&mut Curve>, str: *const u8, len: usize) -> bool {
    let (Some(c), false) = (curve, str.is_null()) else { return false };
    curve::parse(c, unsafe { core::slice::from_raw_parts(str, len) })
}

#[no_mangle]
pub extern "C" fn ssio_curve_compute(curve: Option<&mut Curve>) {
    if let Some(c) = curve {
        curve::compute(c);
    }
}

#[no_mangle]
pub extern "C" fn ssio_curve_min(curve: Option<&Curve>) -> u16 {
    curve.map_or(0, curve::min)
}

#[no_mangle]
pub extern "C" fn ssio_curve_max(curve: Option<&Curve>) -> u16 {
    curve.map_or(0, curve::max)
}

#[no_mangle]
pub extern "C" fn ssio_curve_value(curve: Option<&Curve>, rpm: u16) -> u8 {
    curve.map_or(255, |c| curve::value(c, rpm))
}
