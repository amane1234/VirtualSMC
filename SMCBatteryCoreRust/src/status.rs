//! The real time battery status: _BST, the CBSS supplement and the B0St word. The arithmetic wraps like the
//! 32-bit C++ it replaced.

use crate::info::SUP_NUMBERS;
use crate::manager::{NORMAL_POLL_MS, QUICK_POLL_MS};
use crate::state::{known, BatteryInfo, State, UNKNOWN, VALUE_MAX};

/// Elements of _BST
pub const BST_NUMBERS: usize = 4;

// _BST battery state bits
pub const NOT_CHARGING: u32 = 0;
pub const DISCHARGING: u32 = 1;
pub const CHARGING: u32 = 2;
pub const CRITICAL: u32 = 4;
pub const STATE_MASK: u32 = 3;

/// sbat_update_status(): full, and no statistics update needed
pub const FULL: u32 = 1;
/// sbat_update_status(): no remaining capacity reported
pub const NO_CAPACITY: u32 = 2;

// config bits of CBSS, its element is the bit minus 0x10
const TEMPERATURE: u32 = 0x10;
const TIME_TO_FULL: u32 = 0x11;
const TIME_TO_EMPTY: u32 = 0x12;
const CHARGE_LEVEL: u32 = 0x13;
const AVERAGE_RATE: u32 = 0x14;
const CHARGING_CURRENT: u32 = 0x15;
const CHARGING_VOLTAGE: u32 = 0x16;

const AVERAGE_BOUND_PERCENT: u32 = 25;

/// Returns a mask of the invalid elements; their config bits are cleared
pub fn parse_supplement(st: &mut State, v: &[u32; SUP_NUMBERS], config: &mut i32, average_rate_available: &mut bool) -> u32 {
    let mut rejected = 0;
    for (element, &res) in v.iter().enumerate() {
        let bit = TEMPERATURE + element as u32;
        if *config & (1 << bit) == 0 {
            continue;
        }
        let word = res <= u16::MAX as u32;
        let valid = match bit {
            TEMPERATURE => res != 0 && res < u16::MAX as u32,
            CHARGE_LEVEL => res <= 100,
            _ => word,
        };
        if !valid {
            *config &= !(1 << bit);
            rejected |= 1 << element;
        }
        match (bit, valid) {
            (TEMPERATURE, true) => {
                st.temperature_decikelvin = res as u16;
                if st.publish_temperature_key {
                    st.temperature = (res as f64 - 2731.0) / 10.0;
                }
            }
            (TEMPERATURE, false) => st.publish_temperature_key = false,
            (TIME_TO_FULL, true) => st.time_to_full_hw = res,
            (TIME_TO_EMPTY, true) => st.average_time_to_empty_hw = res,
            (CHARGE_LEVEL, true) => st.charge_level = res as u8,
            (CHARGE_LEVEL, false) => st.charge_level = 0, // let BRSC calculate it again
            (AVERAGE_RATE, true) => st.signed_average_rate_hw = res as u16 as i16 as i32,
            (AVERAGE_RATE, false) => *average_rate_available = false,
            (CHARGING_CURRENT, true) => st.charging_current = res as u16,
            (CHARGING_VOLTAGE, true) => st.charging_voltage = res as u16,
            _ => {}
        }
    }
    rejected
}

fn minutes(capacity: u32, rate: u32) -> u32 {
    let scaled = capacity.wrapping_mul(60);
    scaled.checked_div(rate).unwrap_or(scaled)
}

/// Returns FULL and NO_CAPACITY
pub fn update(st: &mut State, bst: &[u32; BST_NUMBERS], supplement_config: i32, quick_poll: bool) -> u32 {
    let mut notes = 0;
    // supplement_config is negative until the supplement info was read, which must not look like all bits set
    let bits = if supplement_config > 0 { supplement_config as u32 } else { 0 };
    let has = |bit: u32| bits & (1 << bit) != 0;

    st.state = bst[0];
    st.present_rate = bst[1];
    st.present_rate_from_hardware = st.present_rate != 0 && known(st.present_rate);
    st.remaining_capacity = bst[2];
    st.present_voltage = bst[3];
    if st.power_unit_is_watt {
        // Unknown values stay as they are, so the fallbacks below recognise them
        let mv = st.design_voltage;
        let to_mah = |value: u32| {
            if known(value) { (value as u64 * 1000).checked_div(mv as u64).map_or(value, |v| v as u32) } else { value }
        };
        st.present_rate = to_mah(st.present_rate);
        st.remaining_capacity = to_mah(st.remaining_capacity);
    }

    let capacity_known = st.remaining_capacity != 0 && st.remaining_capacity <= VALUE_MAX;

    // REF: https://github.com/acidanthera/bugtracker/issues/565
    st.remaining_capacity = st.remaining_capacity.min(st.last_full_charge_capacity);

    if has(AVERAGE_RATE) {
        st.average_rate = st.signed_average_rate_hw.unsigned_abs();
    } else {
        if st.present_rate == 0 || st.present_rate == UNKNOWN {
            // Without two known readings the difference is the whole capacity and not a rate
            let delta = if capacity_known && st.last_remaining_capacity != 0 {
                st.remaining_capacity.abs_diff(st.last_remaining_capacity)
            } else {
                0
            };
            let interval = 3600 / (if quick_poll { QUICK_POLL_MS } else { NORMAL_POLL_MS } / 1000);
            st.present_rate = delta.wrapping_mul(interval);
        }

        st.average_rate = if st.average_rate == 0 {
            st.present_rate
        } else {
            st.average_rate.wrapping_add(st.present_rate) >> 1
        };

        let high = st.present_rate.wrapping_mul(100 + AVERAGE_BOUND_PERCENT) / 100;
        let low = st.present_rate.wrapping_mul(100 - AVERAGE_BOUND_PERCENT) / 100;
        // not clamp(): the bounds wrap for absurd rates, and low may then exceed high
        if st.average_rate > high {
            st.average_rate = high;
        }
        if st.average_rate < low {
            st.average_rate = low;
        }
    }

    if st.remaining_capacity == 0 || st.remaining_capacity == UNKNOWN {
        notes |= NO_CAPACITY;
        // Zero capacity is not allowed and leads to a boot failure
        st.remaining_capacity = 1;
        st.average_time_to_empty = 1;
        st.run_time_to_empty = 1;
    } else {
        st.average_time_to_empty = if has(TIME_TO_EMPTY) {
            st.average_time_to_empty_hw
        } else {
            minutes(st.remaining_capacity, st.average_rate)
        };
        st.run_time_to_empty = minutes(st.remaining_capacity, st.present_rate);
    }

    if st.present_voltage == 0 || st.present_voltage == UNKNOWN {
        st.present_voltage = st.design_voltage;
    }

    let mut bogus = false;
    match st.state & STATE_MASK {
        NOT_CHARGING => {
            if !st.battery_is_full {
                st.need_update = true;
            }
            st.calculated_ac_adapter_connected = true;
            st.battery_is_full = true;
            st.charging_current = 0;
            st.time_to_full = 0;
            st.signed_present_rate = st.present_rate as i32;
            st.signed_average_rate = st.average_rate as i32;
        }
        DISCHARGING => {
            if st.calculated_ac_adapter_connected {
                st.need_update = true;
            }
            st.calculated_ac_adapter_connected = false;
            st.battery_is_full = false;
            st.charging_current = 0;
            st.time_to_full = 0;
            st.signed_present_rate = st.present_rate.wrapping_neg() as i32;
            st.signed_average_rate = st.average_rate.wrapping_neg() as i32;
        }
        CHARGING => {
            st.calculated_ac_adapter_connected = true;
            st.battery_is_full = false;
            st.time_to_full = if has(TIME_TO_FULL) {
                st.time_to_full_hw
            } else {
                let scaled = st.last_full_charge_capacity.saturating_sub(st.remaining_capacity).wrapping_mul(60);
                scaled.checked_div(st.average_rate).unwrap_or(scaled)
            };
            st.signed_present_rate = st.present_rate as i32;
            st.signed_average_rate = st.average_rate as i32;
        }
        _ => {
            st.battery_is_full = false;
            bogus = true;
        }
    }

    st.last_remaining_capacity = if capacity_known { st.remaining_capacity } else { 0 };

    // AppleSmartBatteryManager sets isCharging=false on a battery failure, so none is reported while charging
    st.bad = st.state & STATE_MASK != CHARGING && st.last_full_charge_capacity < st.design_capacity_warning.wrapping_mul(2);
    st.bogus = bogus;
    st.critical = st.remaining_capacity <= st.design_capacity_low || st.run_time_to_empty < 5 || st.state & CRITICAL != 0;

    // one more poll when a stats update is needed but already full
    if !st.need_update && st.battery_is_full {
        notes |= FULL;
    }
    notes
}

pub fn is_full(st: &State) -> bool {
    st.last_full_charge_capacity > 0
        && known(st.last_full_charge_capacity)
        && st.remaining_capacity > 0
        && known(st.remaining_capacity)
        && st.remaining_capacity >= st.last_full_charge_capacity
}

/// B0St and the SMBus BatteryStatus word, in AlarmWarning format
pub fn battery_status(bi: &BatteryInfo) -> u16 {
    const TERMINATE_CHARGE: u16 = 0x4000;
    const TERMINATE_DISCHARGE: u16 = 0x0800;
    const INITIALIZED: u16 = 0x0080;
    const DISCHARGING_BIT: u16 = 0x0040;
    const FULLY_CHARGED: u16 = 0x0020;
    const FULLY_DISCHARGED: u16 = 0x0010;

    if !bi.connected {
        return 0;
    }
    let mut value = INITIALIZED;
    let st = bi.state.state;
    if st & DISCHARGING != 0 {
        value |= DISCHARGING_BIT;
    }
    if st & CRITICAL != 0 {
        value |= FULLY_DISCHARGED;
    }
    if st & STATE_MASK == NOT_CHARGING {
        if is_full(&bi.state) {
            value |= FULLY_CHARGED;
        }
        value |= TERMINATE_CHARGE;
    }
    if bi.state.bad {
        value |= TERMINATE_CHARGE | TERMINATE_DISCHARGE;
    }
    value
}
