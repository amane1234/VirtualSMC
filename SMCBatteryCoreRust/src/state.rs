//! The structures of BatteryManagerState.hpp. kern_sbat_core.h asserts the same sizes and offsets.

use core::mem::{offset_of, size_of};

/// ACPI's "unknown" (-1)
pub const UNKNOWN: u32 = 0xFFFF_FFFF;
/// Largest ACPI integer value
pub const VALUE_MAX: u32 = 0x8000_0000;
/// Voltage to assume in mV
pub const DUMMY_VOLTAGE: u32 = 12000;
pub const MAX_STRING: usize = 32;
pub const MAX_BATTERIES: usize = 4;
pub const MAX_ADAPTERS: usize = 2;

pub fn known(value: u32) -> bool {
    value != UNKNOWN && value <= VALUE_MAX
}

/// Values from broken firmware can be anywhere in 32 bits: compute in 64 bits and saturate instead of wrapping
pub fn saturate(value: u64, limit: u32) -> u32 {
    value.min(limit as u64) as u32
}

/// mWh to mAh at `mv`; unknown values stay as they are, so that the fallbacks recognise them
pub fn to_mah(value: u32, mv: u32) -> u32 {
    if !known(value) {
        return value;
    }
    (value as u64 * 1000).checked_div(mv as u64).map_or(value, |v| saturate(v, VALUE_MAX))
}

/// BatteryInfo::State
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct State {
    pub state: u32,
    pub present_voltage: u32,
    pub present_rate: u32,
    pub average_rate: u32,
    pub remaining_capacity: u32,
    pub last_full_charge_capacity: u32,
    pub last_remaining_capacity: u32,
    pub design_voltage: u32,
    pub run_time_to_empty: u32,
    pub average_time_to_empty: u32,
    pub average_time_to_empty_hw: u32,
    pub signed_present_rate: i32,
    pub signed_average_rate: i32,
    pub signed_average_rate_hw: i32,
    pub time_to_full: u32,
    pub time_to_full_hw: u32,
    pub charge_level: u8,
    pub design_capacity_warning: u32,
    pub design_capacity_low: u32,
    pub temperature_decikelvin: u16,
    pub charging_current: u16,
    pub charging_voltage: u16,
    pub temperature: f64,
    pub power_unit_is_watt: bool,
    pub calculated_ac_adapter_connected: bool,
    pub bad: bool,
    pub bogus: bool,
    pub critical: bool,
    pub battery_is_full: bool,
    pub need_update: bool,
    pub publish_temperature_key: bool,
    pub present_rate_from_hardware: bool,
}

/// All fields are big endian
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ManufacturerData {
    pub pack_lot_code: u16,
    pub pcb_lot_code: u16,
    pub firmware_version: u16,
    pub hardware_version: u16,
    pub battery_version: u16,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct BatteryInfo {
    pub state: State,
    pub manufacture_date: u16,
    pub design_capacity: u32,
    pub technology: u32,
    pub cycle: u32,
    pub device_name: [u8; MAX_STRING],
    pub serial: [u8; MAX_STRING],
    pub battery_type: [u8; MAX_STRING],
    pub manufacturer: [u8; MAX_STRING],
    pub connected: bool,
    pub manufacturer_data: ManufacturerData,
}

/// BatteryManagerState; acInfo is an array of structs of one bool
#[repr(C)]
#[derive(Default)]
pub struct ManagerState {
    pub batteries: [BatteryInfo; MAX_BATTERIES],
    pub adapters: [bool; MAX_ADAPTERS],
    pub external_power_connected: bool,
}

#[repr(C)]
#[derive(Default)]
pub struct AdapterTrust {
    /// set on wake
    pub suspect: bool,
}

const _: () = assert!(size_of::<State>() == 112 && offset_of!(State, temperature) == 88 && offset_of!(State, present_rate_from_hardware) == 104);
const _: () = assert!(size_of::<BatteryInfo>() == 272 && offset_of!(BatteryInfo, device_name) == 128);
const _: () = assert!(offset_of!(BatteryInfo, connected) == 256 && offset_of!(BatteryInfo, manufacturer_data) == 258);
const _: () = assert!(size_of::<ManagerState>() == 1096 && offset_of!(ManagerState, adapters) == 1088);
const _: () = assert!(size_of::<AdapterTrust>() == 1);
