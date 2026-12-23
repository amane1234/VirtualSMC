//! SMCBatteryManager's battery values, status, power verdicts and SMC/SMBus replies, with the C ABI of
//! Sensors/SMCBatteryManager/kern_sbat_core.h. `no_std`, no allocation, no globals; the object needs nothing from the
//! kernel except memset/memcpy. `panic=abort` with a trapping panic handler. Tests/BatteryDiff.cpp compares it with
//! kern_sbat_core.cpp. IOKit, ACPI, locks, timers and logging stay in C++.

#![cfg_attr(not(test), no_std)]

pub mod info;
pub mod keys;
pub mod manager;
pub mod smbus;
pub mod state;
pub mod status;

use state::{AdapterTrust, BatteryInfo, ManagerState, State, MAX_BATTERIES};

#[cfg(not(test))]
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

// Option<&T> and Option<&mut T> have the ABI of a C pointer, with NULL as None.

#[no_mangle]
pub extern "C" fn sbat_parse_info(bi: Option<&mut BatteryInfo>, values: Option<&[u32; info::INFO_NUMBERS]>, extended: bool) {
    if let (Some(bi), Some(values)) = (bi, values) {
        info::parse(bi, values, extended);
    }
}

#[no_mangle]
pub extern "C" fn sbat_parse_supplement_info(
    bi: Option<&mut BatteryInfo>,
    values: Option<&[u32; info::SUP_NUMBERS]>,
    config: Option<&mut i32>,
    average_rate_available: Option<&mut bool>,
) -> u32 {
    let (Some(bi), Some(values), Some(config), Some(avg)) = (bi, values, config, average_rate_available) else { return 0 };
    info::parse_supplement(bi, values, config, avg)
}

#[no_mangle]
pub extern "C" fn sbat_finish_info(bi: Option<&mut BatteryInfo>, extended: bool) -> u32 {
    bi.map_or(0, |bi| info::finish(bi, extended))
}

#[no_mangle]
pub extern "C" fn sbat_prepare_refresh(bi: Option<&mut BatteryInfo>, old: Option<&BatteryInfo>, supplement_config: i32) {
    if let (Some(bi), Some(old)) = (bi, old) {
        info::prepare_refresh(bi, old, supplement_config);
    }
}

#[no_mangle]
pub extern "C" fn sbat_keep_supplement(bi: Option<&mut BatteryInfo>, old: Option<&BatteryInfo>, supplement_config: i32) {
    if let (Some(bi), Some(old)) = (bi, old) {
        info::keep_supplement(bi, old, supplement_config);
    }
}

#[no_mangle]
pub extern "C" fn sbat_parse_supplement_status(
    st: Option<&mut State>,
    values: Option<&[u32; info::SUP_NUMBERS]>,
    config: Option<&mut i32>,
    average_rate_available: Option<&mut bool>,
) -> u32 {
    let (Some(st), Some(values), Some(config), Some(avg)) = (st, values, config, average_rate_available) else { return 0 };
    status::parse_supplement(st, values, config, avg)
}

#[no_mangle]
pub extern "C" fn sbat_update_status(
    st: Option<&mut State>,
    bst: Option<&[u32; status::BST_NUMBERS]>,
    supplement_config: i32,
    quick_poll: bool,
) -> u32 {
    let (Some(st), Some(bst)) = (st, bst) else { return 0 };
    status::update(st, bst, supplement_config, quick_poll)
}

#[no_mangle]
pub extern "C" fn sbat_battery_status(bi: Option<&BatteryInfo>) -> u16 {
    bi.map_or(0, status::battery_status)
}

#[no_mangle]
pub extern "C" fn sbat_external_power(s: Option<&ManagerState>, batteries: u32, adapters: u32) -> bool {
    s.is_some_and(|s| manager::external_power(s, batteries, adapters))
}

#[no_mangle]
pub extern "C" fn sbat_batteries_connected(s: Option<&ManagerState>, batteries: u32) -> bool {
    s.is_some_and(|s| manager::batteries_connected(s, batteries))
}

#[no_mangle]
pub extern "C" fn sbat_adapters_connected(s: Option<&ManagerState>, batteries: u32, adapters: u32) -> bool {
    s.is_some_and(|s| manager::adapters_connected(s, batteries, adapters))
}

#[no_mangle]
pub extern "C" fn sbat_batteries_full(s: Option<&ManagerState>, batteries: u32) -> bool {
    s.is_some_and(|s| manager::batteries_full(s, batteries))
}

#[no_mangle]
pub extern "C" fn sbat_on_battery(s: Option<&ManagerState>, connected: Option<&[bool; MAX_BATTERIES]>, batteries: u32) -> bool {
    let (Some(s), Some(connected)) = (s, connected) else { return false };
    manager::on_battery(s, connected, batteries)
}

#[no_mangle]
pub extern "C" fn sbat_trust_ignore(t: Option<&AdapterTrust>, on_battery: bool) -> bool {
    t.is_some_and(|t| t.ignore(on_battery))
}

#[no_mangle]
pub extern "C" fn sbat_trust_update(t: Option<&mut AdapterTrust>, reported: bool, on_battery: bool, settled: bool) {
    if let Some(t) = t {
        t.update(reported, on_battery, settled);
    }
}

#[no_mangle]
pub extern "C" fn sbat_poll_delay_ms(now: u64, last_access: u64) -> u32 {
    manager::poll_delay_ms(now, last_access)
}

#[no_mangle]
pub extern "C" fn sbat_quick_poll_count(s: Option<&ManagerState>, batteries: u32) -> u32 {
    s.map_or(manager::QUICK_POLL_COUNT, |s| manager::quick_poll_count(s, batteries))
}

#[no_mangle]
pub extern "C" fn sbat_smbus_reply(
    s: Option<&ManagerState>,
    batteries: u32,
    adapters: u32,
    address: u8,
    protocol: u8,
    command: u8,
    send: Option<&[u8; smbus::DATA]>,
    send_count: u32,
    receive: Option<&mut [u8; smbus::DATA]>,
) -> i32 {
    let (Some(s), Some(send), Some(receive)) = (s, send, receive) else { return -1 };
    let request = smbus::Request { address, protocol, command, send, send_count };
    smbus::reply(s, batteries, adapters, &request, receive).map_or(-1, |n| n as i32)
}

#[no_mangle]
pub extern "C" fn sbat_read_key(
    s: Option<&ManagerState>,
    batteries: u32,
    adapters: u32,
    key: u32,
    index: u32,
    data: Option<&mut [u8; keys::DATA]>,
) {
    if let (Some(s), Some(data)) = (s, data) {
        keys::read(s, batteries, adapters, key, index, data);
    }
}
