//
//  kern_sbat_core.cpp
//  SMCBatteryManager
//
//  C++ implementation of kern_sbat_core.h, used where SMCBatteryCoreRust is not: the ACID32 slice, the Sanitize
//  build and builds with SBAT_RUST=NO. It is also what Tests/BatteryDiff.cpp compares the Rust code with.
//
//  Copyright © 2018 usrsse2. All rights reserved.
//

#include "kern_sbat_core.h"

#if !defined(SBAT_RUST)

#ifdef KERNEL
#include <Headers/kern_util.hpp> // Lilu's strstr
#include <libkern/libkern.h> // sscanf
#else
#include <stdio.h>
#include <string.h>
#endif

namespace {

/* SMBus addresses, protocols, commands and bits; SMCSMBusController.cpp asserts they match Apple's */
enum {
	ManagerAddr = 0xa, BatteryAddr = 0xb,
	ProtocolReadWord = 0x9, ProtocolReadBlock = 0xb,
	ManagerState = 0x01, ManagerStateCont = 0x02,
	ManufacturerAccess = 0x00, Temperature = 0x08, Voltage = 0x09, Current = 0x0a, AverageCurrent = 0x0b,
	RemainingCapacity = 0x0f, FullChargeCapacity = 0x10, RunTimeToEmpty = 0x11, AverageTimeToEmpty = 0x12,
	AverageTimeToFull = 0x13, BatteryStatus = 0x16, CycleCount = 0x17, DesignCapacity = 0x18,
	ManufactureDate = 0x1b, ManufacturerName = 0x20, DeviceName = 0x21, ManufacturerData = 0x23,
	CellVoltage4 = 0x3c, CellVoltage1 = 0x3f, ExtendedPFStatus = 0x53, ExtendedOperationStatus = 0x54,
	AppleHardwareSerial = 0x76, PackReserve = 0x8b, DesignCycleCount9C = 0x9c,
};

enum {
	ACPresentBit = 0x0001, PresentBattABit = 0x0001, ChargingBattABit = 0x0010,
	TerminateChargeAlarmBit = 0x4000, TerminateDischargeAlarmBit = 0x0800, InitializedStatusBit = 0x0080,
	DischargingStatusBit = 0x0040, FullyChargedStatusBit = 0x0020, FullyDischargedStatusBit = 0x0010,
};

/* _BIF / _BIX */
enum { BIFPowerUnit, BIFDesignCapacity, BIFLastFullChargeCapacity, BIFBatteryTechnology, BIFDesignVoltage,
	BIFDesignCapacityOfWarning, BIFDesignCapacityOfLow };
enum { BIXPowerUnit = 1, BIXDesignCapacity, BIXLastFullChargeCapacity, BIXBatteryTechnology, BIXDesignVoltage,
	BIXDesignCapacityOfWarning, BIXDesignCapacityOfLow, BIXCycleCount };
/* CBIS elements and config bits */
enum { BISConfig, BISManufactureDate, BISPackLotCode, BISPCBLotCode, BISFirmwareVersion, BISHardwareVersion,
	BISBatteryVersion };
/* Config bits of CBSS, its element is the bit minus 0x10 */
enum { BSSTemperature = 0x10, BSSTimeToFull, BSSTimeToEmpty, BSSChargeLevel, BSSAverageRate, BSSChargingCurrent,
	BSSChargingVoltage, BSSTemperatureSMBusOnly };
/* _BST */
enum { BSTState, BSTPresentRate, BSTRemainingCapacity, BSTPresentVoltage };

constexpr uint32_t QuickPollInterval = SBAT_QUICK_POLL_MS;
constexpr uint32_t NormalPollInterval = SBAT_NORMAL_POLL_MS;
constexpr uint8_t AverageBoundPercent = 25;

bool known(uint32_t value) {
	return value != BatteryInfo::ValueUnknown && value <= BatteryInfo::ValueMax;
}

bool isFull(const BatteryInfo::State &st) {
	return st.lastFullChargeCapacity > 0 && known(st.lastFullChargeCapacity) &&
		st.remainingCapacity > 0 && known(st.remainingCapacity) &&
		st.remainingCapacity >= st.lastFullChargeCapacity;
}

// Values from broken firmware can be anywhere in 32 bits: compute in 64 bits and saturate instead of wrapping
uint32_t saturate(uint64_t value, uint32_t limit) {
	return value > limit ? limit : static_cast<uint32_t>(value);
}

// Minutes to (dis)charge capacity at rate, or capacity * 60 without a rate
uint32_t minutes(uint32_t capacity, uint32_t rate) {
	const uint64_t scaled = static_cast<uint64_t>(capacity) * 60;
	return saturate(rate ? scaled / rate : scaled, UINT32_MAX);
}

uint16_t swap16(uint32_t value) {
	return __builtin_bswap16(static_cast<uint16_t>(value));
}

void putWord(uint8_t *data, uint16_t value) {
	memcpy(data, &value, sizeof(value));
}

/* SMBus words are 16 bit, the battery state keeps 32-bit values: clamp instead of truncating */
int32_t word(uint8_t *receive, uint32_t value) {
	putWord(receive, static_cast<uint16_t>(value > UINT16_MAX ? UINT16_MAX : value));
	return sizeof(uint16_t);
}

int32_t signedWord(uint8_t *receive, int32_t value) {
	if (value > INT16_MAX) value = INT16_MAX;
	if (value < INT16_MIN) value = INT16_MIN;
	putWord(receive, static_cast<uint16_t>(static_cast<int16_t>(value)));
	return sizeof(uint16_t);
}

/* Copies a string field into a block reply, zero filled and always terminated */
void copyString(uint8_t *receive, const char *src) {
	size_t i = 0;
	for (; i < SBAT_SMBUS_DATA && src[i]; i++)
		receive[i] = static_cast<uint8_t>(src[i]);
	for (; i < SBAT_SMBUS_DATA; i++)
		receive[i] = 0;
	receive[SBAT_SMBUS_DATA - 1] = 0;
}

/* The manufacturing date from a serial number like "...20190131..." or "2019/01/31", in AppleSmartBattery format */
uint16_t dateFromSerial(const char *serial) {
	uint8_t buf[SBAT_SMBUS_DATA];
	copyString(buf, serial);
	const char *p = reinterpret_cast<const char *>(buf);
	bool found = false;
	int year = 2016, month = 2, day = 29;
	while ((p = strstr(p, "20")) != nullptr) { // hope that this code will not survive until 22nd century
		if (sscanf(p, "%04d%02d%02d", &year, &month, &day) == 3 || 		// YYYYMMDD (Lenovo)
			sscanf(p, "%04d/%02d/%02d", &year, &month, &day) == 3) {	// YYYY/MM/DD (HP)
			if (1 <= month && month <= 12 && 1 <= day && day <= 31) {
				found = true;
				break;
			}
		}
		p++;
	}

	if (!found) { // in case we parsed a non-date
		year = 2016;
		month = 2;
		day = 29;
	}
	uint16_t y = static_cast<uint16_t>(year), m = static_cast<uint16_t>(month), d = static_cast<uint16_t>(day);
	return (d & 0x1FU) | ((m & 0xFU) << 5U) | (((y - 1980U) & 0x7FU) << 9U);
}

} // namespace

void sbat_parse_info(BatteryInfo *bi, const uint32_t *values, bool extended) {
	if (extended) {
		if (values[BIXPowerUnit] == 0)
			bi->state.powerUnitIsWatt = true;
		bi->designCapacity               = values[BIXDesignCapacity];
		bi->state.lastFullChargeCapacity = values[BIXLastFullChargeCapacity];
		bi->technology                   = values[BIXBatteryTechnology];
		bi->state.designVoltage          = values[BIXDesignVoltage];
		bi->state.designCapacityWarning  = values[BIXDesignCapacityOfWarning];
		bi->state.designCapacityLow      = values[BIXDesignCapacityOfLow];
		bi->cycle                        = values[BIXCycleCount];
	} else {
		if (values[BIFPowerUnit] == 0)
			bi->state.powerUnitIsWatt = true;
		bi->designCapacity               = values[BIFDesignCapacity];
		bi->state.lastFullChargeCapacity = values[BIFLastFullChargeCapacity];
		bi->technology                   = values[BIFBatteryTechnology];
		bi->state.designVoltage          = values[BIFDesignVoltage];
		bi->state.designCapacityWarning  = values[BIFDesignCapacityOfWarning];
		bi->state.designCapacityLow      = values[BIFDesignCapacityOfLow];
	}
}

uint32_t sbat_parse_supplement_info(BatteryInfo *bi, const uint32_t *values, int32_t *config, bool *averageRateAvailable) {
	uint32_t rejected = 0;
	uint32_t res = values[BISConfig];
	if (res != BatteryInfo::ValueUnknown)
		*config = static_cast<int32_t>(res & INT32_MAX); // negative means not read yet
	if (*config <= 0)
		return rejected;

	auto reject = [&](uint32_t element) {
		*config &= ~(1U << element);
		rejected |= 1U << element;
	};

	if (*config & (1U << BISManufactureDate)) {
		res = values[BISManufactureDate];
		if (res < (((2100U - 1980U) & 0x7FU) << 9U))
			bi->manufactureDate = res;
		else
			reject(BISManufactureDate);
	}

	const struct { uint32_t element; uint16_t *field; } codes[] {
		{BISPackLotCode, &bi->batteryManufacturerData.PackLotCode},
		{BISPCBLotCode, &bi->batteryManufacturerData.PCBLotCode},
		{BISFirmwareVersion, &bi->batteryManufacturerData.FirmwareVersion},
		{BISHardwareVersion, &bi->batteryManufacturerData.HardwareVersion},
		{BISBatteryVersion, &bi->batteryManufacturerData.BatteryVersion},
	};
	for (auto &code : codes) {
		if (*config & (1U << code.element)) {
			res = values[code.element];
			if (res < UINT16_MAX)
				*code.field = swap16(res); // big endian
			else
				reject(code.element);
		}
	}

	if (*config & (1U << BSSAverageRate))
		*averageRateAvailable = true;
	if (!(*config & (1U << BSSTemperatureSMBusOnly)))
		bi->state.publishTemperatureKey = true;
	return rejected;
}

uint32_t sbat_finish_info(BatteryInfo *bi, bool extended) {
	uint32_t notes = 0;
	auto &state = bi->state;
	// ACPI reports unknown values as 0xFFFFFFFF. They must not go through the unit conversion below
	// (the multiplication overflowed into an arbitrary value), and unknown warning/low thresholds are
	// treated as absent: an unknown warning capacity used to mark every battery as bad (BBAD), since
	// lastFullChargeCapacity < 2 * 0xFFFFFFFF is always true.
	if (!state.designVoltage || !known(state.designVoltage))
		state.designVoltage = BatteryInfo::DummyVoltage;
	if (!known(state.designCapacityWarning))
		state.designCapacityWarning = 0;
	if (!known(state.designCapacityLow))
		state.designCapacityLow = 0;
	if (state.powerUnitIsWatt) {
		auto mV = state.designVoltage;
		auto toMAh = [mV](uint32_t value) {
			return known(value) ? saturate(static_cast<uint64_t>(value) * 1000 / mV, BatteryInfo::ValueMax) : value;
		};
		if (known(bi->designCapacity) && toMAh(bi->designCapacity) < 900) {
			notes |= SBAT_INFO_MAH_NOT_MWH;
			state.powerUnitIsWatt = false;
		} else {
			bi->designCapacity = toMAh(bi->designCapacity);
			state.lastFullChargeCapacity = toMAh(state.lastFullChargeCapacity);
			state.designCapacityWarning = toMAh(state.designCapacityWarning);
			state.designCapacityLow = toMAh(state.designCapacityLow);
		}
	}

	if (bi->designCapacity < state.lastFullChargeCapacity) {
		notes |= SBAT_INFO_LOW_DESIGN;
		if (state.lastFullChargeCapacity < BatteryInfo::ValueMax) {
			auto temp = bi->designCapacity;
			bi->designCapacity = state.lastFullChargeCapacity;
			state.lastFullChargeCapacity = temp;
		}
	}

	if (!extended) {
		// Assume battery designed for 1000 cycles
		if (known(bi->designCapacity) && bi->designCapacity && state.lastFullChargeCapacity &&
			state.lastFullChargeCapacity <= bi->designCapacity)
			bi->cycle = static_cast<uint32_t>(static_cast<uint64_t>(bi->designCapacity - state.lastFullChargeCapacity) * 1000 / bi->designCapacity);
		else
			bi->cycle = 0;
	}
	return notes;
}

void sbat_keep_supplement(BatteryInfo *bi, const BatteryInfo *old, int32_t supplementConfig) {
	// Supplement info is only read once per battery, so it has to survive the refresh
	if (supplementConfig >= 0) {
		bi->manufactureDate = old->manufactureDate;
		bi->batteryManufacturerData = old->batteryManufacturerData;
		bi->state.publishTemperatureKey = old->state.publishTemperatureKey;
	}
}

void sbat_prepare_refresh(BatteryInfo *bi, const BatteryInfo *old, int32_t supplementConfig) {
	// Keep the real time state on refresh. Otherwise the keys report an empty battery until the next
	// status update, and a full battery looks newly full and asks for a refresh again on every poll.
	if (old->connected) {
		bi->state = old->state;
		bi->state.needUpdate = false;
		bi->state.powerUnitIsWatt = false;
	}
	sbat_keep_supplement(bi, old, supplementConfig);
	bi->connected = true;
}

uint32_t sbat_parse_supplement_status(BatteryInfo::State *st, const uint32_t *values, int32_t *config, bool *averageRateAvailable) {
	uint32_t rejected = 0;
	uint32_t res;
	auto wanted = [&](uint32_t bit) {
		res = values[bit - BSSTemperature];
		return (*config & (1U << bit)) != 0;
	};
	auto reject = [&](uint32_t bit) {
		*config &= ~(1U << bit);
		rejected |= 1U << (bit - BSSTemperature);
	};

	if (wanted(BSSTemperature)) {
		if (res != 0 && res < UINT16_MAX) {
			st->temperatureDecikelvin = res;
			if (st->publishTemperatureKey)
				st->temperature = (static_cast<double>(res) - 2731) / 10;
		} else {
			reject(BSSTemperature);
			st->publishTemperatureKey = false;
		}
	}
	if (wanted(BSSTimeToFull)) {
		if (res <= UINT16_MAX)
			st->timeToFullHW = res;
		else
			reject(BSSTimeToFull);
	}
	if (wanted(BSSTimeToEmpty)) {
		if (res <= UINT16_MAX)
			st->averageTimeToEmptyHW = res;
		else
			reject(BSSTimeToEmpty);
	}
	if (wanted(BSSChargeLevel)) {
		if (res <= 100) {
			st->chargeLevel = res;
		} else {
			reject(BSSChargeLevel);
			st->chargeLevel = 0; // let BRSC calculate it again
		}
	}
	if (wanted(BSSAverageRate)) {
		if (res <= UINT16_MAX) {
			st->signedAverageRateHW = static_cast<int16_t>(res);
		} else {
			reject(BSSAverageRate);
			*averageRateAvailable = false;
		}
	}
	if (wanted(BSSChargingCurrent)) {
		if (res <= UINT16_MAX)
			st->chargingCurrent = res;
		else
			reject(BSSChargingCurrent);
	}
	if (wanted(BSSChargingVoltage)) {
		if (res <= UINT16_MAX)
			st->chargingVoltage = res;
		else
			reject(BSSChargingVoltage);
	}
	return rejected;
}

uint32_t sbat_update_status(BatteryInfo::State *state, const uint32_t *bst, int32_t supplementConfig, bool quickPoll) {
	auto &st = *state;
	uint32_t notes = 0;
	// supplementConfig is negative until the supplement info was read, which must not look like all bits set
	const uint32_t supplementBits = supplementConfig > 0 ? static_cast<uint32_t>(supplementConfig) : 0;

	st.state = bst[BSTState];
	st.presentRate = bst[BSTPresentRate];
	// With a present rate from _BST, quick polling only refreshes values that the ACPI notification
	// already refreshed; it is needed for the capacity-delta rate estimate below.
	st.presentRateFromHardware = st.presentRate != 0 && known(st.presentRate);
	st.remainingCapacity = bst[BSTRemainingCapacity];
	st.presentVoltage = bst[BSTPresentVoltage];
	if (st.powerUnitIsWatt) {
		// Leave unknown values (0xFFFFFFFF) as they are, so the fallbacks below recognise them;
		// converting them overflowed into an arbitrary rate/capacity
		auto toMAh = [&st](uint32_t value) {
			return (st.designVoltage && known(value)) ?
				saturate(static_cast<uint64_t>(value) * 1000 / st.designVoltage, BatteryInfo::ValueMax) : value;
		};
		st.presentRate = toMAh(st.presentRate);
		st.remainingCapacity = toMAh(st.remainingCapacity);
	}

	const bool remainingCapacityKnown = st.remainingCapacity != 0 && st.remainingCapacity <= BatteryInfo::ValueMax;

	// Sometimes this value can be either reported incorrectly or miscalculated
	// and exceed the actual capacity. Simply workaround it by capping the value.
	// REF: https://github.com/acidanthera/bugtracker/issues/565
	if (st.remainingCapacity > st.lastFullChargeCapacity)
		st.remainingCapacity = st.lastFullChargeCapacity;

	// Average rate calculation
	if (supplementBits & (1U << BSSAverageRate)) {
		st.averageRate = st.signedAverageRateHW < 0 ? -st.signedAverageRateHW : st.signedAverageRateHW;
	} else {
		if (!st.presentRate || (st.presentRate == BatteryInfo::ValueUnknown)) {
			// Without two known readings the difference is the whole capacity and not a rate
			uint32_t delta = 0;
			if (remainingCapacityKnown && st.lastRemainingCapacity != 0)
				delta = (st.remainingCapacity > st.lastRemainingCapacity ?
						 st.remainingCapacity - st.lastRemainingCapacity :
						 st.lastRemainingCapacity - st.remainingCapacity);
			uint32_t interval = quickPoll ? 3600 / (QuickPollInterval / 1000) : 3600 / (NormalPollInterval / 1000);
			st.presentRate = saturate(static_cast<uint64_t>(delta) * interval, INT32_MAX); // reported signed as well
		}

		if (!st.averageRate) {
			st.averageRate = st.presentRate;
		} else {
			st.averageRate = static_cast<uint32_t>((static_cast<uint64_t>(st.averageRate) + st.presentRate) >> 1);
		}

		const uint64_t highAverageBound = static_cast<uint64_t>(st.presentRate) * (100 + AverageBoundPercent) / 100;
		const uint64_t lowAverageBound  = static_cast<uint64_t>(st.presentRate) * (100 - AverageBoundPercent) / 100;
		if (st.averageRate > highAverageBound)
			st.averageRate = static_cast<uint32_t>(highAverageBound);
		if (st.averageRate < lowAverageBound)
			st.averageRate = static_cast<uint32_t>(lowAverageBound);
	}

	// Remaining capacity
	if (!st.remainingCapacity || st.remainingCapacity == BatteryInfo::ValueUnknown) {
		notes |= SBAT_STATUS_NO_CAPACITY;
		// Invalid or zero capacity is not allowed and will lead to boot failure, hack 1 here.
		st.remainingCapacity = st.averageTimeToEmpty = st.runTimeToEmpty = 1;
	} else {
		if (supplementBits & (1U << BSSTimeToEmpty))
			st.averageTimeToEmpty = st.averageTimeToEmptyHW;
		else
			st.averageTimeToEmpty = minutes(st.remainingCapacity, st.averageRate);
		st.runTimeToEmpty = minutes(st.remainingCapacity, st.presentRate);
	}

	// Voltage
	if (!st.presentVoltage || st.presentVoltage == BatteryInfo::ValueUnknown)
		st.presentVoltage = st.designVoltage;

	// Check battery state
	bool bogus = false;
	switch (st.state & SBAT_BST_STATE_MASK) {
		case SBAT_BST_NOT_CHARGING: {
			if (!st.batteryIsFull)
				st.needUpdate = true;
			st.calculatedACAdapterConnected = true;
			st.batteryIsFull = true;
			st.chargingCurrent = 0;
			st.timeToFull = 0;
			st.signedPresentRate = st.presentRate;
			st.signedAverageRate = st.averageRate;
			break;
		}
		case SBAT_BST_DISCHARGING: {
			if (st.calculatedACAdapterConnected)
				st.needUpdate = true;
			st.calculatedACAdapterConnected = false;
			st.batteryIsFull = false;
			st.chargingCurrent = 0;
			st.timeToFull = 0;
			st.signedPresentRate = -st.presentRate;
			st.signedAverageRate = -st.averageRate;
			break;
		}
		case SBAT_BST_CHARGING: {
			st.calculatedACAdapterConnected = true;
			st.batteryIsFull = false;
			if (supplementBits & (1U << BSSTimeToFull)) {
				st.timeToFull = st.timeToFullHW;
			} else {
				uint32_t diff = st.remainingCapacity < st.lastFullChargeCapacity ? st.lastFullChargeCapacity - st.remainingCapacity : 0;
				st.timeToFull = minutes(diff, st.averageRate);
			}
			st.signedPresentRate = st.presentRate;
			st.signedAverageRate = st.averageRate;
			break;
		}
		default: {
			st.batteryIsFull = false;
			bogus = true;
			break;
		}
	}

	st.lastRemainingCapacity = remainingCapacityKnown ? st.remainingCapacity : 0;

	// bool warning  = st.remainingCapacity <= st.designCapacityWarning || st.runTimeToEmpty < 10;
	bool critical = st.remainingCapacity <= st.designCapacityLow || st.runTimeToEmpty < 5;
	if (st.state & SBAT_BST_CRITICAL)
		critical = true;

	// When we report battery failure, AppleSmartBatteryManager sets isCharging=false.
	// So we don't report battery failure when it's charging.
	st.bad = (st.state & SBAT_BST_STATE_MASK) != SBAT_BST_CHARGING && st.lastFullChargeCapacity < 2 * static_cast<uint64_t>(st.designCapacityWarning);
	st.bogus = bogus;
	st.critical = critical;

	// one more poll when a stats update is needed but already full
	if (!st.needUpdate && st.batteryIsFull)
		notes |= SBAT_STATUS_FULL;
	return notes;
}

uint16_t sbat_battery_status(const BatteryInfo *bi) {
	uint16_t value = 0;
	if (bi->connected) {
		value = InitializedStatusBit;
		auto st = bi->state.state;
		if (st & SBAT_BST_DISCHARGING)
			value |= DischargingStatusBit;
		if (st & SBAT_BST_CRITICAL)
			value |= FullyDischargedStatusBit;
		if ((st & SBAT_BST_STATE_MASK) == SBAT_BST_NOT_CHARGING) {
			if (isFull(bi->state))
				value |= FullyChargedStatusBit;
			value |= TerminateChargeAlarmBit;
		}

		if (bi->state.bad) {
			value |= TerminateChargeAlarmBit;
			value |= TerminateDischargeAlarmBit;
		}
	}

	return value;
}

bool sbat_batteries_connected(const BatteryManagerState *s, uint32_t batteries) {
	for (uint32_t i = 0; i < batteries && i < BatteryManagerState::MaxBatteriesSupported; i++)
		if (s->btInfo[i].connected)
			return true;
	return false;
}

bool sbat_adapters_connected(const BatteryManagerState *s, uint32_t batteries, uint32_t adapters) {
	if (adapters) {
		for (uint32_t i = 0; i < adapters && i < BatteryManagerState::MaxAcAdaptersSupported; i++)
			if (s->acInfo[i].connected)
				return true;
	} else {
		for (uint32_t i = 0; i < batteries && i < BatteryManagerState::MaxBatteriesSupported; i++)
			if (s->btInfo[i].state.calculatedACAdapterConnected)
				return true;
	}
	return false;
}

bool sbat_batteries_full(const BatteryManagerState *s, uint32_t batteries) {
	// I am not fully convinced we should assume that batteries are full when there are none, but so be it.
	for (uint32_t i = 0; i < batteries && i < BatteryManagerState::MaxBatteriesSupported; i++)
		if (s->btInfo[i].connected && (s->btInfo[i].state.state & SBAT_BST_STATE_MASK) != SBAT_BST_NOT_CHARGING)
			return false;
	return true;
}

bool sbat_external_power(const BatteryManagerState *s, uint32_t batteries, uint32_t adapters) {
	// Firstly try real adapters
	for (uint32_t i = 0; i < adapters && i < BatteryManagerState::MaxAcAdaptersSupported; i++)
		if (s->acInfo[i].connected)
			return true;

	// Then try calculated adapters
	bool hasBateries = false;
	for (uint32_t i = 0; i < batteries && i < BatteryManagerState::MaxBatteriesSupported; i++) {
		if (s->btInfo[i].connected) {
			// Ignore calculatedACAdapterConnected when real adapters exist!
			if (adapters == 0 && s->btInfo[i].state.calculatedACAdapterConnected)
				return true;
			hasBateries = true;
		}
	}

	// Safe to assume without batteries you need AC
	return hasBateries == false;
}

bool sbat_on_battery(const BatteryManagerState *s, const bool *connected, uint32_t batteries) {
	bool discharging = false, charging = false;
	for (uint32_t i = 0; i < batteries && i < BatteryManagerState::MaxBatteriesSupported; i++) {
		if (connected[i]) {
			auto st = s->btInfo[i].state.state & SBAT_BST_STATE_MASK;
			discharging |= st == SBAT_BST_DISCHARGING;
			charging |= st == SBAT_BST_CHARGING;
		}
	}
	return discharging && !charging;
}

bool sbat_trust_ignore(const AdapterTrust *t, bool onBattery) {
	return t->suspect && onBattery;
}

void sbat_trust_update(AdapterTrust *t, bool reported, bool onBattery, bool settled) {
	if (settled && !(reported && onBattery))
		t->suspect = false;
}

uint32_t sbat_poll_delay_ms(uint64_t now, uint64_t lastAccess) {
	// Computed in 64 bits: as uint8_t, a delta of 256 s or more wrapped around and could look recent
	uint64_t timerDelta = (now - lastAccess) / (1000000ULL * QuickPollInterval);
	if (timerDelta < 55)
		return NormalPollInterval - static_cast<uint32_t>(2 + timerDelta) * QuickPollInterval;
	return NormalPollInterval;
}

uint32_t sbat_quick_poll_count(const BatteryManagerState *s, uint32_t batteries) {
	const uint32_t count = SBAT_QUICK_POLL_COUNT, countWithRate = SBAT_QUICK_POLL_WITH_RATE;
	if (batteries == 0)
		return count;
	for (uint32_t i = 0; i < batteries && i < BatteryManagerState::MaxBatteriesSupported; i++)
		if (!(s->btInfo[i].connected && s->btInfo[i].state.presentRateFromHardware))
			return count;
	return countWithRate;
}

int32_t sbat_smbus_reply(const BatteryManagerState *s, uint32_t batteries, uint32_t adapters, uint8_t address,
						 uint8_t protocol, uint8_t command, const uint8_t *send, uint32_t sendCount, uint8_t *receive) {
	//FIXME: maybe the incoming data show us which battery is queried about? Or it's in the address?
	const BatteryInfo &bi = s->btInfo[0];
	const BatteryInfo::State &st = bi.state;

	if (address == ManagerAddr && protocol == ProtocolReadWord) {
		switch (command) {
			case ManagerStateCont:
				return word(receive, sbat_external_power(s, batteries, adapters) ? ACPresentBit : 0);
			case ManagerState: {
				uint32_t value = 0;
				if (sbat_batteries_connected(s, batteries)) {
					value = PresentBattABit;
					if ((st.state & SBAT_BST_STATE_MASK) == SBAT_BST_CHARGING)
						value |= ChargingBattABit;
				}
				return word(receive, value);
			}
		}
	}

	if (address == BatteryAddr && protocol == ProtocolReadWord) {
		switch (command) {
			case BatteryStatus:
				return word(receive, sbat_battery_status(&bi));
			case ManufacturerAccess:
				// AppleSmartBatteryManager ignores these values.
				if (sendCount == 2 && (send[0] == ExtendedPFStatus || send[0] == ExtendedOperationStatus))
					return word(receive, 0);
				break;
			case PackReserve:
			case DesignCycleCount9C:
				return word(receive, 1000);
			case CellVoltage1:
			case CellVoltage1 - 1:
			case CellVoltage1 - 2:
			case CellVoltage4:
				return word(receive, SBAT_CELL_VOLTAGE);
			case Current:
				return signedWord(receive, st.signedPresentRate);
			case AverageCurrent:
				return signedWord(receive, st.signedAverageRate);
			case RunTimeToEmpty:
				return word(receive, st.runTimeToEmpty);
			case AverageTimeToEmpty:
				return word(receive, st.averageTimeToEmpty);
			case Voltage:
				return word(receive, st.presentVoltage);
			case Temperature:
				return word(receive, st.temperatureDecikelvin);
			case DesignCapacity:
				return word(receive, bi.designCapacity);
			case CycleCount:
				return word(receive, bi.cycle);
			case AverageTimeToFull:
				return word(receive, st.timeToFull);
			case RemainingCapacity:
				return word(receive, st.remainingCapacity);
			case FullChargeCapacity:
				return word(receive, st.lastFullChargeCapacity);
			case ManufactureDate:
				return word(receive, bi.manufactureDate ? bi.manufactureDate : dateFromSerial(bi.serial));
		}
	}

	if (address == BatteryAddr && protocol == ProtocolReadBlock) {
		switch (command) {
			case ManufacturerName:
				copyString(receive, bi.manufacturer);
				return SBAT_SMBUS_DATA;
			case AppleHardwareSerial:
				copyString(receive, bi.serial);
				return SBAT_SMBUS_DATA;
			case DeviceName:
				copyString(receive, bi.deviceName);
				return SBAT_SMBUS_DATA;
			case ManufacturerData:
				memcpy(receive, &bi.batteryManufacturerData, sizeof(bi.batteryManufacturerData));
				return sizeof(bi.batteryManufacturerData);
		}
	}

	// Other commands keep receiveDataCount at 0: a status failure results in retries, which is not wanted.
	return -1;
}

void sbat_read_key(const BatteryManagerState *s, uint32_t batteries, uint32_t adapters, uint32_t key, uint32_t index,
				   uint8_t *data) {
	enum {
		BSInCharging          = 1,
		BSInACPresent         = 2,
		BSInBTOk              = 64,
	};

	const BatteryInfo &bi = s->btInfo[index < BatteryManagerState::MaxBatteriesSupported ? index : 0];
	const BatteryInfo::State &st = bi.state;
	// keys without an index describe the first battery
	const BatteryInfo &first = s->btInfo[0];

	switch (key) {
		case SBAT_KEY_ACID: {
			// Have some dummy value here for now, because ACPI has no means of getting adapter info
			// like power, voltage, serial number through only 2 pins - Vcc and GND.
			static const uint8_t dummy[8] = {0xba, 0xbe, 0x3c, 0x45, 0xc0, 0x03, 0x10, 0x43};
			if (sbat_external_power(s, batteries, adapters))
				memcpy(data, dummy, sizeof(dummy));
			else
				memset(data, 0, sizeof(dummy));
			break;
		}
		case SBAT_KEY_ACIN: data[0] = sbat_external_power(s, batteries, adapters); break;
		case SBAT_KEY_AC_N: data[0] = adapters; break;
		case SBAT_KEY_B0AC: putWord(data, swap16(st.signedPresentRate)); break;
		case SBAT_KEY_B0AV: putWord(data, swap16(st.presentVoltage)); break;
		case SBAT_KEY_B0BI: data[0] = bi.connected; break;
		case SBAT_KEY_B0CT: putWord(data, swap16(bi.cycle)); break;
		case SBAT_KEY_B0FC: putWord(data, swap16(st.lastFullChargeCapacity)); break;
		//TODO: find what is its value when battery is the active power source
		case SBAT_KEY_B0PS: data[0] = data[1] = 0; break;
		case SBAT_KEY_B0RM: putWord(data, swap16(st.remainingCapacity)); break;
		case SBAT_KEY_B0St: putWord(data, swap16(sbat_battery_status(&bi))); break;
		case SBAT_KEY_B0TF:
			if ((st.state & SBAT_BST_STATE_MASK) == SBAT_BST_CHARGING)
				putWord(data, swap16(st.timeToFull > UINT16_MAX ? UINT16_MAX : st.timeToFull));
			else
				putWord(data, 0xffff);
			break;
		case SBAT_KEY_BATP: data[0] = !sbat_external_power(s, batteries, adapters); break;
		// TODO: what's with multiple batteries?
		case SBAT_KEY_BBAD: data[0] = first.state.bad; break;
		case SBAT_KEY_BBIN: data[0] = sbat_batteries_connected(s, batteries); break;
		//TODO: implement this
		case SBAT_KEY_BFCL: data[0] = 100; break;
		case SBAT_KEY_BNum: data[0] = batteries; break;
		case SBAT_KEY_BSIn:
			data[0] = BSInBTOk;
			if (sbat_external_power(s, batteries, adapters)) {
				if (!sbat_batteries_full(s, batteries))
					data[0] |= BSInCharging;
				data[0] |= BSInACPresent;
			}
			break;
		// TODO: what's with multiple batteries?
		case SBAT_KEY_BRSC:
			data[0] = 0;
			if (!batteries || !first.connected)
				data[1] = 0;
			else if (first.state.chargeLevel)
				data[1] = first.state.chargeLevel;
			else if (first.state.lastFullChargeCapacity > 0 && known(first.state.lastFullChargeCapacity))
				data[1] = saturate(static_cast<uint64_t>(first.state.remainingCapacity) * 100 / first.state.lastFullChargeCapacity, 100);
			else
				data[1] = 0;
			break;
		case SBAT_KEY_CHBI: putWord(data, swap16(first.state.chargingCurrent)); break;
		case SBAT_KEY_CHBV: putWord(data, swap16(first.state.chargingVoltage)); break;
		// TODO: does it have any other values?
		case SBAT_KEY_CHLC: data[0] = batteries > 0 && first.connected && isFull(first.state) ? 2 : 1; break;
	}
}

#endif /* !SBAT_RUST */
