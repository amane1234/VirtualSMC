//! Tachometer and voltage conversions, from FintekDevice.cpp, ITEDevice.cpp, WinbondDevice.cpp and
//! ECDeviceGeneric.cpp. Float results become integers the way the C++ compiled for x86_64 does it: cvttss2si
//! (32-bit) and then the low 16 bits, so out-of-range values (a divisor of 0, a very small count) give the same
//! numbers as before instead of saturating.

/// `(uint16_t)f` as clang compiles it for x86_64
pub fn f32_to_u16(f: f32) -> u16 {
    let v = if f.is_nan() || f >= 2147483648.0 || f < -2147483648.0 { i32::MIN } else { f as i32 };
    v as u16
}

pub fn fintek(high: u8, low: u8) -> u16 {
    let mut value = ((high as i32) << 8) as i16;
    value = (value as i32 | low as i32) as i16;
    if value > 0 {
        value = if value < 0x0fff { f32_to_u16(1.5e6f32 / value as f32) as i16 } else { 0 };
    }
    value as u16
}

pub fn ite8(index: u8, value: u8, divisor_reg: u8) -> u16 {
    if index > 2 {
        // devices using this reading routine cannot have more than 3 fans
        return 0;
    }
    let value = value as u32;
    // bits 0-2 - FAN1, bits 3-5 - FAN2, bit 6 - FAN3, bit 7 - reserved
    let divisor_byte = divisor_reg & 0x7F;
    let mut shift = (divisor_byte >> (3 * index)) & 0x7;
    if index == 2 {
        // bit 6: set -> divisor = 8, unset -> divisor = 2
        shift = if shift == 0 { 1 } else { 3 };
    }
    let divisor = (1u32 << shift) as u8 as u32;
    if value > 0 && value < 0xff {
        f32_to_u16(1.35e6f32 / (value * divisor) as f32)
    } else {
        0
    }
}

pub fn ite16(value: u16) -> u16 {
    if value > 0x3f && value < 0xffff {
        f32_to_u16((1.35e6f32 + value as f32) / (value as u32 * 2) as f32)
    } else {
        0
    }
}

pub fn winbond_vrm(raw: u8, vrm_config: u8) -> f32 {
    let v = raw as f32;
    if vrm_config & 0x01 == 0 {
        0.016f32 * v // VRM8 formula
    } else {
        0.00488f32 * v + 0.69f32 // VRM9 formula
    }
}

pub fn ec_generic(val: u16, is_word: bool, inverse: bool, mul: u32, div: u32, dividend: u32) -> u16 {
    let mut val = val;
    if inverse {
        val = ((if is_word { 0xFFFFi32 } else { 0xFFi32 }) - val as i32) as u16;
    }
    if div == 0 {
        return 0; // the C++ divides by it (the constructor makes sure it is not 0)
    }
    let r = (val as u32).wrapping_mul(mul) / div;
    if dividend != 0 && r != 0 {
        return (dividend / r) as u16;
    }
    r as u16
}

fn set_bit(target: u64, bit: u32, value: u32) -> u64 {
    if (value & 1) == value && bit <= 63 {
        let mask = 1u64 << bit;
        return if value > 0 { target | mask } else { target & !mask };
    }
    value as u64
}

fn bit_at(bits: u64, pos: u8) -> u64 {
    bits.checked_shr(pos as u32).unwrap_or(0) & 1
}

/// WinbondDevice::updateTachometers without the register access: old: the 5 divisor registers as read,
/// counts: the tachometer registers, bit0/1/2: where the three divisor bits of each fan are.
pub fn winbond(old: &[u8], counts: &[u8], bit0: &[u8], bit1: &[u8], bit2: &[u8], rpm: &mut [u16], new_bytes: &mut [u8]) {
    let mut bits = 0u64;
    for &b in old.iter().take(5) {
        bits = (bits << 8) | b as u64;
    }
    let mut new_bits = bits;
    // zip, not indexing: the object must not contain a panic path
    for ((((&count, &b0), &b1), &b2), rpm) in counts.iter().zip(bit0).zip(bit1).zip(bit2).zip(rpm) {
        // assemble fan divisor
        let mut offset = ((bit_at(bits, b2) << 2) | (bit_at(bits, b1) << 1) | bit_at(bits, b0)) as u8;
        let divisor = (1u32 << offset) as u8 as u32;
        let count = count as u32;
        // update fan divisor
        if count > 192 && offset < 7 {
            offset += 1;
        } else if count < 96 && offset > 0 {
            offset -= 1;
        }
        *rpm = if count < 0xff { f32_to_u16(1.35e6f32 / (count * divisor) as f32) } else { 0 };
        new_bits = set_bit(new_bits, b2 as u32, ((offset >> 2) & 1) as u32);
        new_bits = set_bit(new_bits, b1 as u32, ((offset >> 1) & 1) as u32);
        new_bits = set_bit(new_bits, b0 as u32, (offset & 1) as u32);
    }
    // the registers as they are to be written: [0] is the most significant byte, like in `bits`
    for (i, out) in new_bytes.iter_mut().take(5).enumerate() {
        *out = (new_bits >> (8 * (4 - i))) as u8;
    }
}
