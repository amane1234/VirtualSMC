//
//  Dptf.hpp
//  SMCDellSensors
//
//  Intel DPTF passive policy of the Dell Latitude 14" UMA boards, taken from the GDDV data of the firmware
//  (nb14uu tables). Free of kernel dependencies and of floating point: power in mW, temperatures in 0.1 K
//  as ACPI _TMP returns them.
//

#ifndef Dptf_hpp
#define Dptf_hpp

#include <stdint.h>
#include <stddef.h>

namespace Dptf {

// IETM ODVP element 3, set by Dell's thermal mode SMBIOS call (class 17, select 19)
static constexpr uint32_t Balance = 1, Cool = 2, Quiet = 4, Performance = 8;

enum Load { Light, Active, Sustained };

enum Sensor { Skin, Memory, Ssd, Cpu, SensorCount };

struct Limits {
	uint32_t pl1;
	uint32_t pl2;
};

// PPCC range of PL1
static constexpr uint32_t MinMw = 5000, MaxMw = 35000;
// PSVT: one step of 250 mW every second
static constexpr uint32_t StepMw = 250;
// In use when a sensor cannot be read
static constexpr uint32_t FallbackPl1Mw = 13000, FallbackPl2Mw = 25000;
// Workload estimate from the package power, one tick is a second. Intel's classifier is not public.
static constexpr uint32_t ActiveMw = 8000, LightMw = 5000, LightTicks = 20, SustainedTicks = 28;

inline uint32_t normalizeMode(uint32_t mode) {
	return mode == Cool || mode == Quiet || mode == Performance ? mode : Balance;
}

// APAT: the limits of each mode and workload. "Battery" equals the light load, "Semi" equals "Bursty".
inline Limits workloadLimits(uint32_t mode, Load load) {
	switch (normalizeMode(mode)) {
		case Cool:
			return {13000, 51000};
		case Quiet:
			return {12000, 15000};
		case Performance:
			return load == Light ? Limits {27000, 64000} : Limits {32000, 60000};
		default:
			if (load == Light)
				return {15000, 64000};
			return {35000, load == Sustained ? 55000U : 64000U};
	}
}

struct Rule {
	uint8_t sensor;
	uint16_t temp;	// 0.1 K
	uint16_t mw;	// PL1 to move to
};

// PSVT tables of the four modes
static constexpr Rule BalanceRules[] {
	{Ssd, 3632, 5000}, {Skin, 3362, 35000}, {Skin, 3382, 15000}, {Skin, 3472, 15000},
	{Memory, 3312, 13000}, {Memory, 3392, 13000}, {Memory, 3632, 5000}, {Cpu, 3722, 5000}
};
static constexpr Rule PerformanceRules[] {
	{Ssd, 3632, 5000}, {Skin, 3362, 35000}, {Skin, 3402, 15000}, {Skin, 3472, 15000},
	{Memory, 3312, 13000}, {Memory, 3392, 13000}, {Memory, 3632, 5000}, {Cpu, 3722, 5000}
};
static constexpr Rule CoolRules[] {
	{Skin, 3202, 12000}, {Skin, 3232, 5000}, {Memory, 3332, 5000}, {Ssd, 3632, 5000}, {Cpu, 3722, 5000}
};
static constexpr Rule QuietRules[] {
	{Skin, 3252, 8000}, {Skin, 3282, 5000}, {Memory, 3332, 5000}, {Ssd, 3632, 5000}, {Cpu, 3722, 5000}
};

// 0 is "not read", 3000 and 3500 are what the firmware returns when the EC cannot be read
inline bool validTemp(uint32_t temp) {
	return temp >= 2000 && temp <= 4500 && temp != 3000 && temp != 3500;
}

// Each sensor picks its hottest exceeded row, the sensors together pick the lowest of these limits
inline uint32_t thermalTarget(uint32_t mode, const uint32_t (&temps)[SensorCount]) {
	const Rule *rules = BalanceRules;
	size_t count = sizeof(BalanceRules) / sizeof(Rule);
	switch (normalizeMode(mode)) {
		case Cool:
			rules = CoolRules;
			count = sizeof(CoolRules) / sizeof(Rule);
			break;
		case Quiet:
			rules = QuietRules;
			count = sizeof(QuietRules) / sizeof(Rule);
			break;
		case Performance:
			rules = PerformanceRules;
			count = sizeof(PerformanceRules) / sizeof(Rule);
			break;
	}

	uint32_t target = MaxMw;
	for (uint8_t sensor = 0; sensor < SensorCount; sensor++) {
		uint32_t exceeded = 0, limit = MaxMw;
		for (size_t i = 0; i < count; i++) {
			if (rules[i].sensor == sensor && temps[sensor] >= rules[i].temp && rules[i].temp >= exceeded) {
				exceeded = rules[i].temp;
				limit = rules[i].mw;
			}
		}
		if (limit < target)
			target = limit;
	}
	return target;
}

struct State {
	uint32_t avgMw {0};
	Load load {Light};
	uint32_t activeTicks {0};
	uint32_t quietTicks {0};
	uint32_t thermalMw {15000};
};

inline void updateLoad(State &state, uint32_t mw) {
	state.avgMw = static_cast<uint32_t>(static_cast<int32_t>(state.avgMw) +
		(static_cast<int32_t>(mw) - static_cast<int32_t>(state.avgMw)) / 8);
	if (state.load == Light) {
		if (state.avgMw > ActiveMw) {
			state.load = Active;
			state.activeTicks = state.quietTicks = 0;
		}
		return;
	}
	state.quietTicks = state.avgMw < LightMw ? state.quietTicks + 1 : 0;
	if (state.quietTicks >= LightTicks)
		state.load = Light;
	else if (state.activeTicks < SustainedTicks && ++state.activeTicks == SustainedTicks)
		state.load = Sustained;
}

// One second of the policy
inline Limits tick(State &state, uint32_t mode, const uint32_t (&temps)[SensorCount]) {
	for (uint32_t temp : temps) {
		if (!validTemp(temp)) {
			// Ramp up from the fallback once the sensors answer again
			if (state.thermalMw > FallbackPl1Mw)
				state.thermalMw = FallbackPl1Mw;
			return {FallbackPl1Mw, FallbackPl2Mw};
		}
	}

	uint32_t target = thermalTarget(mode, temps);
	if (state.thermalMw > target)
		state.thermalMw -= state.thermalMw - target < StepMw ? state.thermalMw - target : StepMw;
	else
		state.thermalMw += target - state.thermalMw < StepMw ? target - state.thermalMw : StepMw;

	auto limits = workloadLimits(mode, state.load);
	if (state.thermalMw < limits.pl1)
		limits.pl1 = state.thermalMw;
	if (limits.pl1 < MinMw)
		limits.pl1 = MinMw;
	return limits;
}

// Average power between two reads of MSR_PKG_ENERGY_STATUS, which wraps at 32 bits.
// One unit is 1/2^energyShift J.
inline uint32_t powerMw(uint32_t previous, uint32_t now, uint32_t energyShift, uint32_t elapsedMs) {
	if (!elapsedMs)
		return 0;
	uint64_t delta = static_cast<uint32_t>(now - previous);
	return static_cast<uint32_t>(delta * 1000000 / (static_cast<uint64_t>(elapsedMs) << energyShift));
}

// MSR_PKG_POWER_LIMIT: PL1 in bits 14:0, PL2 in bits 46:32, both in 1/2^powerShift W, lock in bit 63.
// Only these two fields change, enable bits and time windows stay as the firmware set them.
inline bool locked(uint64_t raw) {
	return raw >> 63;
}

inline uint64_t withLimits(uint64_t raw, uint32_t powerShift, Limits limits) {
	uint64_t pl1 = (static_cast<uint64_t>(limits.pl1) << powerShift) / 1000 & 0x7FFF;
	uint64_t pl2 = (static_cast<uint64_t>(limits.pl2) << powerShift) / 1000 & 0x7FFF;
	return (raw & ~(0x7FFFULL | (0x7FFFULL << 32))) | pl1 | (pl2 << 32);
}

inline Limits limitsOf(uint64_t raw, uint32_t powerShift) {
	return {static_cast<uint32_t>(((raw & 0x7FFF) * 1000) >> powerShift),
		static_cast<uint32_t>((((raw >> 32) & 0x7FFF) * 1000) >> powerShift)};
}

}

#endif /* Dptf_hpp */
