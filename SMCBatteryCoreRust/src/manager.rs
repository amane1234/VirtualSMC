//! Verdicts over all batteries and adapters, the distrust of _PSR after wake, and the polling schedule.

use crate::state::{AdapterTrust, BatteryInfo, ManagerState, MAX_ADAPTERS, MAX_BATTERIES};
use crate::status::{CHARGING, DISCHARGING, NOT_CHARGING, STATE_MASK};

pub const QUICK_POLL_MS: u32 = 1000;
pub const NORMAL_POLL_MS: u32 = 60000;
/// Quick polls after an ACPI notification or a wake
pub const QUICK_POLL_COUNT: u32 = 60;
/// The same when every _BST reports a present rate: each poll costs SMIs on Dell, and few are needed then
pub const QUICK_POLL_WITH_RATE: u32 = 10;

fn batteries_in_use(s: &ManagerState, count: u32) -> &[BatteryInfo] {
    &s.batteries[..(count as usize).min(MAX_BATTERIES)]
}

fn any_adapter(s: &ManagerState, count: u32) -> bool {
    s.adapters[..(count as usize).min(MAX_ADAPTERS)].contains(&true)
}

pub fn batteries_connected(s: &ManagerState, batteries: u32) -> bool {
    batteries_in_use(s, batteries).iter().any(|b| b.connected)
}

/// The real adapters, or the ones assumed from _BST on machines without
pub fn adapters_connected(s: &ManagerState, batteries: u32, adapters: u32) -> bool {
    if adapters != 0 {
        any_adapter(s, adapters)
    } else {
        batteries_in_use(s, batteries).iter().any(|b| b.state.calculated_ac_adapter_connected)
    }
}

pub fn batteries_full(s: &ManagerState, batteries: u32) -> bool {
    batteries_in_use(s, batteries).iter().all(|b| !b.connected || b.state.state & STATE_MASK == NOT_CHARGING)
}

pub fn external_power(s: &ManagerState, batteries: u32, adapters: u32) -> bool {
    if any_adapter(s, adapters) {
        return true;
    }
    let mut connected = batteries_in_use(s, batteries).iter().filter(|b| b.connected).peekable();
    // without batteries the machine must be on AC
    if connected.peek().is_none() {
        return true;
    }
    // calculated adapters are ignored when real ones exist
    adapters == 0 && connected.any(|b| b.state.calculated_ac_adapter_connected)
}

/// A connected battery is discharging and none is charging
pub fn on_battery(s: &ManagerState, connected: &[bool; MAX_BATTERIES], batteries: u32) -> bool {
    let mut discharging = false;
    let mut charging = false;
    for (b, _) in batteries_in_use(s, batteries).iter().zip(connected).filter(|(_, &c)| c) {
        discharging |= b.state.state & STATE_MASK == DISCHARGING;
        charging |= b.state.state & STATE_MASK == CHARGING;
    }
    discharging && !charging
}

/// Some firmware keeps returning the pre-sleep _PSR value after wake until the charger is replugged. _BST stays
/// correct, so after a wake an adapter report contradicting it is ignored until they agree. Not applied
/// otherwise: a weak adapter may legitimately discharge the battery while connected.
impl AdapterTrust {
    pub fn ignore(&self, on_battery: bool) -> bool {
        self.suspect && on_battery
    }

    /// settled: quick polling after the wake is over, the values had time to refresh
    pub fn update(&mut self, reported: bool, on_battery: bool, settled: bool) {
        if settled && !(reported && on_battery) {
            self.suspect = false;
        }
    }
}

/// Delay of the next normal poll; times in ns. A recent SMBus access moves it to just before the next one.
pub fn poll_delay_ms(now: u64, last_access: u64) -> u32 {
    let delta = now.wrapping_sub(last_access) / (1_000_000 * QUICK_POLL_MS as u64);
    if delta < 55 {
        NORMAL_POLL_MS - (2 + delta as u32) * QUICK_POLL_MS
    } else {
        NORMAL_POLL_MS
    }
}

pub fn quick_poll_count(s: &ManagerState, batteries: u32) -> u32 {
    let in_use = batteries_in_use(s, batteries);
    if !in_use.is_empty() && in_use.iter().all(|b| b.connected && b.state.present_rate_from_hardware) {
        QUICK_POLL_WITH_RATE
    } else {
        QUICK_POLL_COUNT
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn distrust_of_psr_after_wake() {
        let mut t = AdapterTrust::default();
        // not after a wake: a weak adapter discharging the battery stays connected
        assert!(!t.ignore(true));

        // stale _PSR=1 after a wake while discharging
        t.suspect = true;
        assert!(t.ignore(true));
        t.update(true, true, false);
        t.update(true, true, true);
        assert!(t.ignore(true));

        // _BST briefly not discharging during quick polling must not end the distrust
        t.update(true, false, false);
        assert!(t.ignore(true));

        // charger plugged in: connected at once, trusted again once settled
        assert!(!t.ignore(false));
        t.update(true, false, true);
        assert!(!t.ignore(true));

        // firmware that reports the unplug correctly ends the distrust as well
        t.suspect = true;
        t.update(false, true, true);
        assert!(!t.suspect);
    }
}
