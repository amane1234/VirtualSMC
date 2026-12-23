//! The values of the SMC keys. TB0T stays in C++: VirtualSMC encodes it.

use crate::manager::{batteries_connected, batteries_full, external_power};
use crate::state::{known, saturate, ManagerState, MAX_BATTERIES};
use crate::status::{battery_status, is_full, CHARGING, STATE_MASK};

/// Bytes of the largest value written here (ACID)
pub const DATA: usize = 8;

/// SBAT_KEY_* in kern_sbat_core.h, in the same order
#[derive(Clone, Copy)]
enum Key {
    Acid, Acin, AcN, B0Ac, B0Av, B0Bi, B0Ct, B0Fc, B0Ps, B0Rm, B0St, B0Tf, Batp, Bbad, Bbin, Bfcl, BNum, BsIn, Brsc, Chbi,
    Chbv, Chlc,
}

const KEYS: [Key; 22] = {
    use Key::*;
    [Acid, Acin, AcN, B0Ac, B0Av, B0Bi, B0Ct, B0Fc, B0Ps, B0Rm, B0St, B0Tf, Batp, Bbad, Bbin, Bfcl, BNum, BsIn, Brsc, Chbi, Chbv, Chlc]
};

/// SMC integers are big endian
fn put(data: &mut [u8; DATA], value: u32) {
    data[..2].copy_from_slice(&(value as u16).to_be_bytes());
}

pub fn read(s: &ManagerState, batteries: u32, adapters: u32, key: u32, index: u32, data: &mut [u8; DATA]) {
    let Some(&key) = KEYS.get(key as usize) else { return };
    let bi = &s.batteries[if (index as usize) < MAX_BATTERIES { index as usize } else { 0 }];
    let st = &bi.state;
    // keys without an index describe the first battery
    let first = &s.batteries[0];
    let external = || external_power(s, batteries, adapters);

    match key {
        // Dummy value: ACPI has no means of getting the adapter's power, voltage or serial number
        Key::Acid => *data = if external() { [0xba, 0xbe, 0x3c, 0x45, 0xc0, 0x03, 0x10, 0x43] } else { [0; DATA] },
        Key::Acin => data[0] = external() as u8,
        Key::AcN => data[0] = adapters as u8,
        Key::B0Ac => put(data, st.signed_present_rate as u32),
        Key::B0Av => put(data, st.present_voltage),
        Key::B0Bi => data[0] = bi.connected as u8,
        Key::B0Ct => put(data, bi.cycle),
        Key::B0Fc => put(data, st.last_full_charge_capacity),
        // TODO: find what is its value when battery is the active power source
        Key::B0Ps => data[..2].fill(0),
        Key::B0Rm => put(data, st.remaining_capacity),
        Key::B0St => put(data, battery_status(bi) as u32),
        Key::B0Tf => {
            let charging = st.state & STATE_MASK == CHARGING;
            put(data, if charging { st.time_to_full.min(u16::MAX as u32) } else { 0xffff })
        }
        Key::Batp => data[0] = !external() as u8,
        // TODO: what's with multiple batteries?
        Key::Bbad => data[0] = first.state.bad as u8,
        Key::Bbin => data[0] = batteries_connected(s, batteries) as u8,
        // TODO: implement this
        Key::Bfcl => data[0] = 100,
        Key::BNum => data[0] = batteries as u8,
        Key::BsIn => {
            const CHARGING_BIT: u8 = 1;
            const AC_PRESENT: u8 = 2;
            const BATTERY_OK: u8 = 64;
            data[0] = BATTERY_OK;
            if external() {
                if !batteries_full(s, batteries) {
                    data[0] |= CHARGING_BIT;
                }
                data[0] |= AC_PRESENT;
            }
        }
        // TODO: what's with multiple batteries?
        Key::Brsc => {
            let f = &first.state;
            data[0] = 0;
            data[1] = if batteries == 0 || !first.connected {
                0
            } else if f.charge_level != 0 {
                f.charge_level
            } else if known(f.last_full_charge_capacity) {
                let percent = (f.remaining_capacity as u64 * 100).checked_div(f.last_full_charge_capacity as u64);
                percent.map_or(0, |v| saturate(v, 100) as u8)
            } else {
                0
            };
        }
        Key::Chbi => put(data, first.state.charging_current as u32),
        Key::Chbv => put(data, first.state.charging_voltage as u32),
        // TODO: does it have any other values?
        Key::Chlc => data[0] = if batteries > 0 && first.connected && is_full(&first.state) { 2 } else { 1 },
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn percent(remaining: u32, full: u32) -> u8 {
        // SAFETY: zero is valid for every field
        let mut s: ManagerState = unsafe { core::mem::zeroed() };
        s.batteries[0].connected = true;
        s.batteries[0].state.remaining_capacity = remaining;
        s.batteries[0].state.last_full_charge_capacity = full;
        let mut data = [0; DATA];
        read(&s, 1, 0, Key::Brsc as u32, 0, &mut data);
        data[1]
    }

    #[test]
    fn charge_percentage_does_not_wrap() {
        assert_eq!(percent(2500, 5000), 50);
        assert_eq!(percent(0x8000_0000, 0x8000_0000), 100);
        assert_eq!(percent(6000, 5000), 100);
    }
}
