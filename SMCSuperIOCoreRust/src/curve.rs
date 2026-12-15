//! The fan PWM curve of ITEDevice.cpp: 256 points (index = pwm, value = rpm, 0xFFFF = no point), parsed from the
//! "fanN-pwm" property ("rpm,pwm|rpm,pwm|..."), interpolated, and searched.

use crate::tach::f32_to_u16;

pub type Curve = [u16; 256];
const NONE: u16 = u16::MAX;

pub fn reset(c: &mut Curve) {
    c.fill(NONE);
}

/// strtoul(s, NULL, 10) of the kernel: blanks, a sign, decimal digits; ULONG_MAX on overflow
fn strtoul(s: &[u8]) -> u64 {
    let mut i = 0;
    while i < s.len() && matches!(s[i], b' ' | b'\t' | b'\n' | 0x0b | 0x0c | b'\r') {
        i += 1;
    }
    let mut neg = false;
    if i < s.len() && (s[i] == b'-' || s[i] == b'+') {
        neg = s[i] == b'-';
        i += 1;
    }
    let mut acc: u64 = 0;
    let mut overflow = false;
    while i < s.len() && s[i].is_ascii_digit() {
        match acc.checked_mul(10).and_then(|a| a.checked_add((s[i] - b'0') as u64)) {
            Some(a) => acc = a,
            None => overflow = true,
        }
        i += 1;
    }
    if overflow {
        u64::MAX
    } else if neg {
        acc.wrapping_neg()
    } else {
        acc
    }
}

/// curveFromStr: tokens split by '|' (strsep), each "rpm,pwm[,ignored]"; a token without a comma is skipped.
/// The text ends at the first NUL. Returns whether a point was found.
pub fn parse(c: &mut Curve, text: &[u8]) -> bool {
    let end = text.iter().position(|&b| b == 0).unwrap_or(text.len());
    let mut found = false;
    for token in text[..end].split(|&b| b == b'|') {
        let Some(comma) = token.iter().position(|&b| b == b',') else { continue };
        let rpm_s = &token[..comma];
        let rest = &token[comma + 1..];
        let pwm_s = &rest[..rest.iter().position(|&b| b == b',').unwrap_or(rest.len())];
        let rpm = strtoul(rpm_s) as u16;
        let pwm = strtoul(pwm_s) as u8;
        c[pwm as usize] = rpm;
        found = true;
    }
    found
}

/// lerp() of ITEDevice.cpp: float arguments, double arithmetic (1.0 is a double), float result
fn lerp(a: f32, b: f32, f: f32) -> f32 {
    (a as f64 * (1.0f64 - f as f64) + (b * f) as f64) as f32
}

pub fn compute(c: &mut Curve) {
    let mut i = 0usize;
    while i <= 255 {
        if c[i] != NONE {
            let mut j = i + 1;
            while j <= 255 {
                if c[j] != NONE {
                    // No points in between
                    if j == i + 1 {
                        break;
                    }
                    // We have the 2 points now so lets interpolate in between them.
                    for k in i + 1..=j {
                        c[k] = f32_to_u16(lerp(c[i] as f32, c[j] as f32, (k - i) as f32 / (j - i) as f32));
                    }
                    i = j - 1;
                    break;
                }
                j += 1;
            }
        }
        i += 1;
    }
}

/// 0 when there is no point at all
pub fn min(c: &Curve) -> u16 {
    c.iter().copied().find(|&v| v != NONE).unwrap_or(0)
}

pub fn max(c: &Curve) -> u16 {
    c.iter().rev().copied().find(|&v| v != NONE).unwrap_or(0)
}

/// the lowest pwm whose rpm reaches `rpm`, else the highest pwm with a point, else 255
pub fn value(c: &Curve, rpm: u16) -> u8 {
    for (i, &v) in c.iter().enumerate() {
        if v != NONE && v >= rpm {
            return i as u8;
        }
    }
    for i in (0..256).rev() {
        if c[i] != NONE {
            return i as u8;
        }
    }
    255
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_and_compute() {
        let mut c = [0u16; 256];
        reset(&mut c);
        assert!(parse(&mut c, b"0,0|1000,100|3000,255"));
        compute(&mut c);
        assert_eq!(min(&c), 0);
        assert_eq!(max(&c), 3000);
        assert_eq!(c[50], 500);
        assert_eq!(value(&c, 1000), 100);
        assert_eq!(value(&c, 5000), 255);
    }

    #[test]
    fn empty_and_garbage() {
        let mut c = [0u16; 256];
        reset(&mut c);
        assert!(!parse(&mut c, b""));
        assert!(!parse(&mut c, b"abc|def"));
        assert_eq!((min(&c), max(&c), value(&c, 1)), (0, 0, 255));
        assert!(parse(&mut c, b" 12 , -1x"));
        assert_eq!(c[255], 12);
    }
}
