//! The static battery information: _BIF/_BIX values and the CBIS supplement.

use crate::state::{known, to_mah, BatteryInfo, DUMMY_VOLTAGE, UNKNOWN, VALUE_MAX};

/// Leading integers of _BIF/_BIX taken by the parser
pub const INFO_NUMBERS: usize = 9;
/// Elements of CBIS and CBSS
pub const SUP_NUMBERS: usize = 7;

/// sbat_finish_info(): reports mWh but uses mAh
pub const MAH_NOT_MWH: u32 = 1;
/// sbat_finish_info(): design capacity was below the last full charge
pub const LOW_DESIGN: u32 = 2;

// config bits of CBIS; CBSS bits start at 0x10
const MANUFACTURE_DATE: usize = 1;
const AVERAGE_RATE_BIT: u32 = 0x14;
const TEMPERATURE_SMBUS_ONLY_BIT: u32 = 0x17;

pub fn parse(bi: &mut BatteryInfo, v: &[u32; INFO_NUMBERS], extended: bool) {
    // _BIX has a revision before the fields it shares with _BIF, and the cycle count after them
    let [unit, design, full, technology, voltage, warning, low] = if extended {
        [v[1], v[2], v[3], v[4], v[5], v[6], v[7]]
    } else {
        [v[0], v[1], v[2], v[3], v[4], v[5], v[6]]
    };
    if unit == 0 {
        bi.state.power_unit_is_watt = true;
    }
    bi.design_capacity = design;
    bi.state.last_full_charge_capacity = full;
    bi.technology = technology;
    bi.state.design_voltage = voltage;
    bi.state.design_capacity_warning = warning;
    bi.state.design_capacity_low = low;
    if extended {
        bi.cycle = v[8];
    }
}

/// Returns a mask of the elements that were invalid; their config bits are cleared
pub fn parse_supplement(bi: &mut BatteryInfo, v: &[u32; SUP_NUMBERS], config: &mut i32, average_rate_available: &mut bool) -> u32 {
    if v[0] != UNKNOWN {
        *config = (v[0] & i32::MAX as u32) as i32; // negative means not read yet
    }
    if *config <= 0 {
        return 0;
    }

    let mut rejected = 0;
    let data = &mut bi.manufacturer_data;
    let fields: [(usize, &mut u16, u32); 6] = [
        (MANUFACTURE_DATE, &mut bi.manufacture_date, ((2100 - 1980) & 0x7F) << 9),
        (2, &mut data.pack_lot_code, u16::MAX as u32),
        (3, &mut data.pcb_lot_code, u16::MAX as u32),
        (4, &mut data.firmware_version, u16::MAX as u32),
        (5, &mut data.hardware_version, u16::MAX as u32),
        (6, &mut data.battery_version, u16::MAX as u32),
    ];
    for ((element, field, limit), &value) in fields.into_iter().zip(&v[1..]) {
        if *config & (1 << element) == 0 {
            continue;
        }
        if value < limit {
            // the date is used as it is, the codes are big endian
            *field = if element == MANUFACTURE_DATE { value as u16 } else { (value as u16).swap_bytes() };
        } else {
            *config &= !(1 << element);
            rejected |= 1 << element;
        }
    }

    if *config & (1 << AVERAGE_RATE_BIT) != 0 {
        *average_rate_available = true;
    }
    if *config & (1 << TEMPERATURE_SMBUS_ONLY_BIT) == 0 {
        bi.state.publish_temperature_key = true;
    }
    rejected
}

/// Validates the values, converts mWh and estimates the cycle count of _BIF batteries
pub fn finish(bi: &mut BatteryInfo, extended: bool) -> u32 {
    let mut notes = 0;
    let st = &mut bi.state;
    // Unknown values must not go through the unit conversion, and unknown warning/low thresholds are absent
    if st.design_voltage == 0 || !known(st.design_voltage) {
        st.design_voltage = DUMMY_VOLTAGE;
    }
    if !known(st.design_capacity_warning) {
        st.design_capacity_warning = 0;
    }
    if !known(st.design_capacity_low) {
        st.design_capacity_low = 0;
    }
    if st.power_unit_is_watt {
        let mv = st.design_voltage;
        if known(bi.design_capacity) && to_mah(bi.design_capacity, mv) < 900 {
            notes |= MAH_NOT_MWH;
            st.power_unit_is_watt = false;
        } else {
            bi.design_capacity = to_mah(bi.design_capacity, mv);
            st.last_full_charge_capacity = to_mah(st.last_full_charge_capacity, mv);
            st.design_capacity_warning = to_mah(st.design_capacity_warning, mv);
            st.design_capacity_low = to_mah(st.design_capacity_low, mv);
        }
    }

    if bi.design_capacity < st.last_full_charge_capacity {
        notes |= LOW_DESIGN;
        if st.last_full_charge_capacity < VALUE_MAX {
            core::mem::swap(&mut bi.design_capacity, &mut st.last_full_charge_capacity);
        }
    }

    if !extended {
        // Assume battery designed for 1000 cycles
        let (design, full) = (bi.design_capacity, st.last_full_charge_capacity);
        bi.cycle = if known(design) && design != 0 && full != 0 && full <= design {
            ((design - full) as u64 * 1000).checked_div(design as u64).map_or(0, |v| v as u32)
        } else {
            0
        };
    }
    notes
}

/// Supplement info is only read once per battery, so it has to survive a refresh
pub fn keep_supplement(bi: &mut BatteryInfo, old: &BatteryInfo, supplement_config: i32) {
    if supplement_config >= 0 {
        bi.manufacture_date = old.manufacture_date;
        bi.manufacturer_data = old.manufacturer_data;
        bi.state.publish_temperature_key = old.state.publish_temperature_key;
    }
}

/// bi: a new BatteryInfo about to be filled
pub fn prepare_refresh(bi: &mut BatteryInfo, old: &BatteryInfo, supplement_config: i32) {
    // Keep the real time state, otherwise the keys report an empty battery until the next status update
    if old.connected {
        bi.state = old.state;
        bi.state.need_update = false;
        bi.state.power_unit_is_watt = false;
    }
    keep_supplement(bi, old, supplement_config);
    bi.connected = true;
}

#[cfg(test)]
mod tests {
    use super::*;

    fn cycle(design: u32, full: u32) -> u32 {
        // SAFETY: zero is valid for every field
        let mut bi: BatteryInfo = unsafe { core::mem::zeroed() };
        bi.design_capacity = design;
        bi.state.last_full_charge_capacity = full;
        finish(&mut bi, false);
        bi.cycle
    }

    #[test]
    fn estimated_cycles_do_not_wrap() {
        assert_eq!(cycle(5000, 4000), 200);
        assert_eq!(cycle(VALUE_MAX, 1), 999);
        assert_eq!(cycle(UNKNOWN, 4000), 0);
        assert_eq!(cycle(5000, UNKNOWN), 0);
    }
}
