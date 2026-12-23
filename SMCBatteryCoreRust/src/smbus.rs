//! The replies to the SMBus requests of AppleSmartBatteryManager.

use crate::manager::{batteries_connected, external_power};
use crate::state::ManagerState;
use crate::status::{battery_status, CHARGING, STATE_MASK};

/// kSMBusMaximumDataSize
pub const DATA: usize = 32;
/// defaultBatteryCellVoltage
const CELL_VOLTAGE: u32 = 16000;

const MANAGER_ADDR: u8 = 0xa;
const BATTERY_ADDR: u8 = 0xb;
const READ_WORD: u8 = 0x9;
const READ_BLOCK: u8 = 0xb;

pub struct Request<'a> {
    pub address: u8,
    pub protocol: u8,
    pub command: u8,
    pub send: &'a [u8; DATA],
    pub send_count: u32,
}

/// SMBus words are 16 bit, the battery state keeps 32-bit values: clamp instead of truncating
fn word(receive: &mut [u8; DATA], value: u32) -> Option<usize> {
    receive[..2].copy_from_slice(&(value.min(u16::MAX as u32) as u16).to_ne_bytes());
    Some(2)
}

fn signed_word(receive: &mut [u8; DATA], value: i32) -> Option<usize> {
    receive[..2].copy_from_slice(&(value.clamp(i16::MIN as i32, i16::MAX as i32) as i16).to_ne_bytes());
    Some(2)
}

/// A string field as a block: up to the first NUL, zero filled and always terminated
fn terminated(src: &[u8; DATA]) -> [u8; DATA] {
    let mut out = [0; DATA];
    for (o, &c) in out.iter_mut().zip(src.iter().take(DATA - 1).take_while(|&&c| c != 0)) {
        *o = c;
    }
    out
}

fn string(receive: &mut [u8; DATA], src: &[u8; DATA]) -> Option<usize> {
    *receive = terminated(src);
    Some(DATA)
}

/// Returns the receive data count, None to leave the transaction as it is
pub fn reply(s: &ManagerState, batteries: u32, adapters: u32, r: &Request, receive: &mut [u8; DATA]) -> Option<usize> {
    // FIXME: maybe the incoming data show which battery is queried about? Or it's in the address?
    let bi = &s.batteries[0];
    let st = &bi.state;

    match (r.address, r.protocol, r.command) {
        // ManagerStateCont
        (MANAGER_ADDR, READ_WORD, 0x02) => word(receive, external_power(s, batteries, adapters) as u32),
        // ManagerState: battery A present, and charging
        (MANAGER_ADDR, READ_WORD, 0x01) => {
            let mut value = 0;
            if batteries_connected(s, batteries) {
                value = 0x0001;
                if st.state & STATE_MASK == CHARGING {
                    value |= 0x0010;
                }
            }
            word(receive, value)
        }
        (BATTERY_ADDR, READ_WORD, command) => match command {
            0x16 => word(receive, battery_status(bi) as u32),
            // ManufacturerAccess, PF and operation status: AppleSmartBatteryManager ignores the values
            0x00 if r.send_count == 2 && (r.send[0] == 0x53 || r.send[0] == 0x54) => word(receive, 0),
            // PackReserve, DesignCycleCount9C
            0x8b | 0x9c => word(receive, 1000),
            0x3c..=0x3f => word(receive, CELL_VOLTAGE),
            0x0a => signed_word(receive, st.signed_present_rate),
            0x0b => signed_word(receive, st.signed_average_rate),
            0x11 => word(receive, st.run_time_to_empty),
            0x12 => word(receive, st.average_time_to_empty),
            0x09 => word(receive, st.present_voltage),
            0x08 => word(receive, st.temperature_decikelvin as u32),
            0x18 => word(receive, bi.design_capacity),
            0x17 => word(receive, bi.cycle),
            0x13 => word(receive, st.time_to_full),
            0x0f => word(receive, st.remaining_capacity),
            0x10 => word(receive, st.last_full_charge_capacity),
            0x1b => {
                let date = if bi.manufacture_date != 0 { bi.manufacture_date } else { date_from_serial(&bi.serial) };
                word(receive, date as u32)
            }
            _ => None,
        },
        (BATTERY_ADDR, READ_BLOCK, 0x20) => string(receive, &bi.manufacturer),
        (BATTERY_ADDR, READ_BLOCK, 0x76) => string(receive, &bi.serial),
        (BATTERY_ADDR, READ_BLOCK, 0x21) => string(receive, &bi.device_name),
        (BATTERY_ADDR, READ_BLOCK, 0x23) => {
            let d = &bi.manufacturer_data;
            let codes = [d.pack_lot_code, d.pcb_lot_code, d.firmware_version, d.hardware_version, d.battery_version];
            for (out, code) in receive.chunks_exact_mut(2).zip(codes) {
                out.copy_from_slice(&code.to_ne_bytes());
            }
            Some(2 * codes.len())
        }
        _ => None,
    }
}

/// One `%0Nd` of sscanf: white space, which does not count, then a sign and digits within `width`
fn scan(s: &[u8], pos: &mut usize, width: usize) -> Option<i32> {
    let at = |i: usize| s.get(i).copied().unwrap_or(0);
    while matches!(at(*pos), b' ' | 9..=13) {
        *pos += 1;
    }
    let end = *pos + width;
    let mut i = *pos;
    let negative = at(i) == b'-';
    if negative || at(i) == b'+' {
        i += 1;
    }
    let first = i;
    let mut value = 0i32;
    while i < end && at(i).is_ascii_digit() {
        value = value.wrapping_mul(10).wrapping_add((at(i) - b'0') as i32);
        i += 1;
    }
    if i == first {
        return None;
    }
    *pos = i;
    Some(if negative { value.wrapping_neg() } else { value })
}

fn scan_date(s: &[u8], separator: Option<u8>) -> Option<(i32, i32, i32)> {
    let mut pos = 0;
    let mut field = |width, first: bool| {
        if let (false, Some(c)) = (first, separator) {
            if s.get(pos) != Some(&c) {
                return None;
            }
            pos += 1;
        }
        scan(s, &mut pos, width)
    };
    Some((field(4, true)?, field(2, false)?, field(2, false)?))
}

/// The manufacturing date from a serial number like "...20190131..." (Lenovo) or "2019/01/31" (HP), in
/// AppleSmartBattery format. 2016-02-29 when there is none.
pub fn date_from_serial(serial: &[u8; DATA]) -> u16 {
    let buf = terminated(serial);
    let len = buf.iter().position(|&c| c == 0).unwrap_or(DATA);
    let text = &buf[..len];

    let (year, month, day) = (0..text.len())
        .map(|i| &text[i..])
        .filter(|p| p.starts_with(b"20"))
        .filter_map(|p| scan_date(p, None).or_else(|| scan_date(p, Some(b'/'))))
        .find(|&(_, month, day)| (1..=12).contains(&month) && (1..=31).contains(&day))
        .unwrap_or((2016, 2, 29));

    let year = (year as u16 as u32).wrapping_sub(1980) & 0x7F;
    ((day as u32 & 0x1F) | ((month as u32 & 0xF) << 5) | (year << 9)) as u16
}

#[cfg(test)]
mod tests {
    use super::*;

    fn date(serial: &str) -> (u32, u32, u32) {
        let mut buf = [0; DATA];
        buf[..serial.len()].copy_from_slice(serial.as_bytes());
        let v = date_from_serial(&buf) as u32;
        ((v >> 9) + 1980, (v >> 5) & 0xF, v & 0x1F)
    }

    #[test]
    fn dates_in_serial_numbers() {
        assert_eq!(date("LG 20190131 A"), (2019, 1, 31));
        assert_eq!(date("HP 2021/7/4"), (2021, 7, 4));
        assert_eq!(date("20999999 20181205"), (2018, 12, 5));
        assert_eq!(date("12345"), (2016, 2, 29));
        assert_eq!(date(""), (2016, 2, 29));
    }
}
