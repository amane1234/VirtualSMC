//
//  kern_sbat_core.h
//  SMCBatteryManager
//
//  Everything SMCBatteryManager computes, parses or decides: ACPI battery values, the battery status, the
//  external power verdict and the replies to SMC keys and SMBus requests. Implemented in Rust
//  (SMCBatteryCoreRust, linked as target/obj/sbat_core.o into the x86_64 slice of the Debug and Release builds).
//  The 32-bit (ACID32) slice, the Sanitize build and a build with SBAT_RUST=NO use kern_sbat_core.cpp. IOKit, ACPI, locks, timers and logging stay in the callers.
//  Tests/BatteryDiff.cpp compares the two.
//
//  No function here locks: the caller holds whatever guards the structures it passes.
//

#ifndef kern_sbat_core_h
#define kern_sbat_core_h

#include <stddef.h>
#include <stdint.h>
#include "BatteryManagerState.hpp"

// Opt in: only the configurations that build and link the Rust object define this (build setting SBAT_RUST)
#if defined(__LP64__) && defined(SBAT_RUST_YES)
#define SBAT_RUST 1
#endif

#ifdef __LP64__
// SMCBatteryCoreRust/src/state.rs declares the same layout
static_assert(sizeof(BatteryInfo::State) == 112 && offsetof(BatteryInfo::State, temperature) == 88 &&
			  offsetof(BatteryInfo::State, presentRateFromHardware) == 104, "BatteryInfo::State layout");
static_assert(sizeof(BatteryInfo) == 272 && offsetof(BatteryInfo, deviceName) == 128 &&
			  offsetof(BatteryInfo, connected) == 256 && offsetof(BatteryInfo, batteryManufacturerData) == 258, "BatteryInfo layout");
static_assert(sizeof(BatteryManagerState) == 1096 && offsetof(BatteryManagerState, acInfo) == 1088, "BatteryManagerState layout");
static_assert(sizeof(AdapterTrust) == 1, "AdapterTrust layout");
#endif

/* Battery polling: intervals in ms, and quick polls after a notification (without and with a _BST present rate) */
#define SBAT_QUICK_POLL_MS          1000u
#define SBAT_NORMAL_POLL_MS         60000u
#define SBAT_QUICK_POLL_COUNT       60u
#define SBAT_QUICK_POLL_WITH_RATE   10u

/* _BST battery state bits */
#define SBAT_BST_NOT_CHARGING 0u
#define SBAT_BST_DISCHARGING  1u
#define SBAT_BST_CHARGING     2u
#define SBAT_BST_CRITICAL     4u
#define SBAT_BST_STATE_MASK   3u

/* Leading integers of _BIF/_BIX the parser takes, the package sizes of _BST, CBIS and CBSS */
#define SBAT_INFO_NUMBERS 9
#define SBAT_BST_NUMBERS  4
#define SBAT_SUP_NUMBERS  7

/* sbat_update_status() */
#define SBAT_STATUS_FULL        1u /* full, and no statistics update needed */
#define SBAT_STATUS_NO_CAPACITY 2u /* no remaining capacity reported */

/* sbat_finish_info() */
#define SBAT_INFO_MAH_NOT_MWH 1u /* reports mWh but uses mAh */
#define SBAT_INFO_LOW_DESIGN  2u /* design capacity was below the last full charge */

/* sbat_read_key() */
enum {
	SBAT_KEY_ACID, SBAT_KEY_ACIN, SBAT_KEY_AC_N, SBAT_KEY_B0AC, SBAT_KEY_B0AV, SBAT_KEY_B0BI, SBAT_KEY_B0CT,
	SBAT_KEY_B0FC, SBAT_KEY_B0PS, SBAT_KEY_B0RM, SBAT_KEY_B0St, SBAT_KEY_B0TF, SBAT_KEY_BATP, SBAT_KEY_BBAD,
	SBAT_KEY_BBIN, SBAT_KEY_BFCL, SBAT_KEY_BNum, SBAT_KEY_BSIn, SBAT_KEY_BRSC, SBAT_KEY_CHBI, SBAT_KEY_CHBV,
	SBAT_KEY_CHLC, SBAT_KEY_COUNT
};

#define SBAT_CELL_VOLTAGE 16000 /* defaultBatteryCellVoltage */
#define SBAT_SMBUS_DATA 32 /* kSMBusMaximumDataSize */

#ifdef __cplusplus
extern "C" {
#endif

/* values: elements 0..8 of _BIF or _BIX (extended), 0xFFFFFFFF where missing. Strings are read by the caller. */
void sbat_parse_info(BatteryInfo *bi, const uint32_t *values, bool extended);
/* values: CBIS. Returns a mask of the fields (bit = element) that were invalid and are now ignored. */
uint32_t sbat_parse_supplement_info(BatteryInfo *bi, const uint32_t *values, int32_t *config, bool *averageRateAvailable);
/* Validates the values, converts mWh, estimates the cycle count of _BIF batteries. Returns SBAT_INFO_* */
uint32_t sbat_finish_info(BatteryInfo *bi, bool extended);
/* bi: a new BatteryInfo about to be filled; keeps what has to survive the refresh of old */
void sbat_prepare_refresh(BatteryInfo *bi, const BatteryInfo *old, int32_t supplementConfig);
void sbat_keep_supplement(BatteryInfo *bi, const BatteryInfo *old, int32_t supplementConfig);

/* values: CBSS. Returns a mask of the invalid elements, like sbat_parse_supplement_info(). */
uint32_t sbat_parse_supplement_status(BatteryInfo::State *st, const uint32_t *values, int32_t *config, bool *averageRateAvailable);
/* bst: _BST. Returns SBAT_STATUS_* */
uint32_t sbat_update_status(BatteryInfo::State *st, const uint32_t *bst, int32_t supplementConfig, bool quickPoll);
/* B0St and the SMBus BatteryStatus word */
uint16_t sbat_battery_status(const BatteryInfo *bi);

/* batteries and adapters: how many of the array entries are in use */
bool sbat_external_power(const BatteryManagerState *s, uint32_t batteries, uint32_t adapters);
bool sbat_batteries_connected(const BatteryManagerState *s, uint32_t batteries);
bool sbat_adapters_connected(const BatteryManagerState *s, uint32_t batteries, uint32_t adapters);
bool sbat_batteries_full(const BatteryManagerState *s, uint32_t batteries);
/* A connected battery is discharging and none is charging; connected has an entry per possible battery */
bool sbat_on_battery(const BatteryManagerState *s, const bool *connected, uint32_t batteries);
bool sbat_trust_ignore(const AdapterTrust *t, bool onBattery);
void sbat_trust_update(AdapterTrust *t, bool reported, bool onBattery, bool settled);
/* Delay of the next normal poll, in ms; times in ns */
uint32_t sbat_poll_delay_ms(uint64_t now, uint64_t lastAccess);
/* Quick polls to do after an ACPI notification or a wake */
uint32_t sbat_quick_poll_count(const BatteryManagerState *s, uint32_t batteries);

/* send, receive: SBAT_SMBUS_DATA bytes. Returns the receiveDataCount, or -1 to leave the transaction as it is. */
int32_t sbat_smbus_reply(const BatteryManagerState *s, uint32_t batteries, uint32_t adapters, uint8_t address,
						 uint8_t protocol, uint8_t command, const uint8_t *send, uint32_t sendCount, uint8_t *receive);
/* key: SBAT_KEY_*; data: the value of the SMC key, at least 8 bytes */
void sbat_read_key(const BatteryManagerState *s, uint32_t batteries, uint32_t adapters, uint32_t key, uint32_t index,
				   uint8_t *data);

#ifdef __cplusplus
}
#endif

#endif /* kern_sbat_core_h */
