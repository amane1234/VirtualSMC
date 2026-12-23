// Compares SMCBatteryCoreRust with kern_sbat_core.cpp, the C++ used where Rust is not (ref_sbat_*).
//   make -C Tests test_battery [CASES=n]
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../Sensors/SMCBatteryManager/kern_sbat_core.h"
#include "ref_sbat_decls.h"

static uint64_t rngState = 0x9E3779B97F4A7C15ull;
static uint32_t rnd() {
	rngState ^= rngState << 13; rngState ^= rngState >> 7; rngState ^= rngState << 17;
	return (uint32_t)(rngState >> 16);
}
static long failures = 0;
static long testCase = 0;
#define CHECK(cond, what) do { if (!(cond) && failures++ < 20) printf("FAIL case %ld: %s\n", testCase, what); } while (0)
#define SAME(a, b) CHECK(memcmp(&(a), &(b), sizeof(a)) == 0, #a " != " #b)

// ACPI values: mostly plausible ones and the edges
static uint32_t num() {
	switch (rnd() % 14) {
		case 0: return 0;
		case 1: return 1;
		case 2: return rnd() % 8;
		case 3: return 0xFFFFFFFF;
		case 4: return 0x80000000;
		case 5: return 0x7FFFFFFF;
		case 6: return 0xFFFF;
		case 7: return 0x10000;
		case 8: return rnd();
		case 9: return 10800 + rnd() % 2500;
		case 10: return rnd() % 120;
		default: return 500 + rnd() % 8000;
	}
}

static void text(char *s) {
	static const char alphabet[] = "2222000000191345789////  -+abZ\t";
	uint32_t len = rnd() % 4 ? rnd() % 32 : 32; // 32: no terminator
	for (uint32_t i = 0; i < 32; i++)
		s[i] = i < len ? alphabet[rnd() % (sizeof(alphabet) - 1)] : 0;
}

static void randomInfo(BatteryInfo &bi) {
	auto &s = bi.state;
	s.state = rnd() % 4 ? rnd() % 8 : num();
	uint32_t *words[] = { &s.presentVoltage, &s.presentRate, &s.averageRate, &s.remainingCapacity, &s.lastFullChargeCapacity,
		&s.lastRemainingCapacity, &s.designVoltage, &s.runTimeToEmpty, &s.averageTimeToEmpty, &s.averageTimeToEmptyHW,
		&s.timeToFull, &s.timeToFullHW, &s.designCapacityWarning, &s.designCapacityLow, &bi.designCapacity, &bi.technology, &bi.cycle };
	for (auto word : words)
		*word = num();
	s.signedPresentRate = (int32_t)num();
	s.signedAverageRate = (int32_t)num();
	s.signedAverageRateHW = (int16_t)num();
	s.chargeLevel = rnd() % 3 ? 0 : rnd();
	s.temperatureDecikelvin = num();
	s.chargingCurrent = num();
	s.chargingVoltage = num();
	s.temperature = (int)(rnd() % 1000) / 10.0;
	bool *flags[] = { &s.powerUnitIsWatt, &s.calculatedACAdapterConnected, &s.bad, &s.bogus, &s.critical, &s.batteryIsFull,
		&s.needUpdate, &s.publishTemperatureKey, &s.presentRateFromHardware, &bi.connected };
	for (auto flag : flags)
		*flag = rnd() & 1;
	bi.manufactureDate = rnd() % 2 ? 0 : rnd();
	bi.batteryManufacturerData.PackLotCode = rnd();
	bi.batteryManufacturerData.BatteryVersion = rnd();
	text(bi.deviceName);
	text(bi.serial);
	text(bi.batteryType);
	text(bi.manufacturer);
}

static int32_t config() {
	switch (rnd() % 5) {
		case 0: return -1;
		case 1: return 0;
		case 2: return 0x00FF007F;
		default: return rnd() & 0x00FF007F;
	}
}

int main() {
	long cases = getenv("CASES") ? atol(getenv("CASES")) : 20000;

	// zeroed so that padding compares equal
	static BatteryManagerState state;
	static BatteryInfo a, b, old;
	memset((void *)&state, 0, sizeof(state));
	memset((void *)&old, 0, sizeof(old));

	for (testCase = 0; testCase < cases; testCase++) {
		for (auto &info : state.btInfo)
			randomInfo(info);
		for (auto &ac : state.acInfo)
			ac.connected = rnd() % 4 == 0;
		const uint32_t batteries = rnd() % 6, adapters = rnd() % 4;
		const bool extended = rnd() & 1, quick = rnd() & 1;

		// static information: a refresh of a random battery
		randomInfo(old);
		int32_t cfgA = config(), cfgB = cfgA;
		memset((void *)&a, 0, sizeof(a));
		a.state.temperatureDecikelvin = 2931;
		a.state.chargingVoltage = 8000;
		a.state.batteryIsFull = true;
		memcpy((void *)&b, &a, sizeof(a));
		sbat_prepare_refresh(&a, &old, cfgA);
		ref_sbat_prepare_refresh(&b, &old, cfgB);
		SAME(a, b);
		uint32_t values[SBAT_INFO_NUMBERS], supplement[SBAT_SUP_NUMBERS];
		for (auto &v : values)
			v = num();
		for (auto &v : supplement)
			v = rnd() % 2 ? num() : rnd() % 0x10000;
		if (rnd() % 2)
			supplement[0] = config();
		sbat_parse_info(&a, values, extended);
		ref_sbat_parse_info(&b, values, extended);
		SAME(a, b);
		bool avgA = false, avgB = false;
		CHECK(sbat_parse_supplement_info(&a, supplement, &cfgA, &avgA) ==
			  ref_sbat_parse_supplement_info(&b, supplement, &cfgB, &avgB), "supplement info mask");
		SAME(a, b);
		SAME(cfgA, cfgB);
		SAME(avgA, avgB);
		CHECK(sbat_finish_info(&a, extended) == ref_sbat_finish_info(&b, extended), "finish notes");
		SAME(a, b);
		sbat_keep_supplement(&a, &old, cfgA);
		ref_sbat_keep_supplement(&b, &old, cfgB);
		SAME(a, b);

		// real time status: several polls on the same state
		memcpy((void *)&b, &a, sizeof(a));
		for (int poll = 0; poll < 4; poll++) {
			int32_t c1 = config(), c2 = c1;
			for (auto &v : supplement)
				v = rnd() % 2 ? num() : rnd() % 0x10000;
			CHECK(sbat_parse_supplement_status(&a.state, supplement, &c1, &avgA) ==
				  ref_sbat_parse_supplement_status(&b.state, supplement, &c2, &avgB), "supplement status mask");
			SAME(c1, c2);
			SAME(avgA, avgB);
			uint32_t bst[SBAT_BST_NUMBERS] = { rnd() % 8 ? rnd() % 8 : num(), num(), num(), num() };
			CHECK(sbat_update_status(&a.state, bst, c1, quick) == ref_sbat_update_status(&b.state, bst, c2, quick), "status notes");
			SAME(a, b);
			CHECK(sbat_battery_status(&a) == ref_sbat_battery_status(&b), "battery status");
		}

		// verdicts
		bool connected[4] = { bool(rnd() & 1), bool(rnd() & 1), bool(rnd() & 1), bool(rnd() & 1) };
		CHECK(sbat_external_power(&state, batteries, adapters) == ref_sbat_external_power(&state, batteries, adapters), "external power");
		CHECK(sbat_batteries_connected(&state, batteries) == ref_sbat_batteries_connected(&state, batteries), "batteries connected");
		CHECK(sbat_adapters_connected(&state, batteries, adapters) == ref_sbat_adapters_connected(&state, batteries, adapters), "adapters connected");
		CHECK(sbat_batteries_full(&state, batteries) == ref_sbat_batteries_full(&state, batteries), "batteries full");
		CHECK(sbat_on_battery(&state, connected, batteries) == ref_sbat_on_battery(&state, connected, batteries), "on battery");
		CHECK(sbat_quick_poll_count(&state, batteries) == ref_sbat_quick_poll_count(&state, batteries), "quick poll count");
		uint64_t last = ((uint64_t)rnd() << 32) | rnd();
		uint64_t now = rnd() % 4 ? last + (uint64_t)(rnd() % 400) * 1000000000ull + rnd() % 1000000000 : rnd();
		CHECK(sbat_poll_delay_ms(now, last) == ref_sbat_poll_delay_ms(now, last), "poll delay");
		AdapterTrust t1, t2;
		t1.suspect = t2.suspect = rnd() & 1;
		bool reported = rnd() & 1, onBattery = rnd() & 1, settled = rnd() & 1;
		CHECK(sbat_trust_ignore(&t1, onBattery) == ref_sbat_trust_ignore(&t2, onBattery), "trust ignore");
		sbat_trust_update(&t1, reported, onBattery, settled);
		ref_sbat_trust_update(&t2, reported, onBattery, settled);
		SAME(t1, t2);

		// SMC keys, including an unknown one
		for (uint32_t key = 0; key <= SBAT_KEY_COUNT; key++) {
			uint32_t index = rnd() % 6;
			uint8_t d1[8], d2[8];
			memset(d1, 0x55, sizeof(d1));
			memset(d2, 0x55, sizeof(d2));
			sbat_read_key(&state, batteries, adapters, key, index, d1);
			ref_sbat_read_key(&state, batteries, adapters, key, index, d2);
			SAME(d1, d2);
		}

		// SMBus requests
		const uint8_t addresses[] = { 0x9, 0xa, 0xb, 0xd }, protocols[] = { 0x8, 0x9, 0xb };
		for (int command = 0; command < 256; command++) {
			uint8_t address = rnd() % 4 ? (rnd() % 4 ? 0xb : 0xa) : addresses[rnd() % 4];
			uint8_t protocol = rnd() % 8 ? (rnd() % 3 ? 0x9 : 0xb) : protocols[rnd() % 3];
			uint8_t send[SBAT_SMBUS_DATA] = { uint8_t(rnd() % 2 ? 0x53 + rnd() % 3 : rnd()) };
			uint32_t sendCount = rnd() % 4;
			uint8_t r1[SBAT_SMBUS_DATA] {}, r2[SBAT_SMBUS_DATA] {};
			int32_t n1 = sbat_smbus_reply(&state, batteries, adapters, address, protocol, command, send, sendCount, r1);
			int32_t n2 = ref_sbat_smbus_reply(&state, batteries, adapters, address, protocol, command, send, sendCount, r2);
			SAME(n1, n2);
			SAME(r1, r2);
		}
	}

	printf("battery: %ld cases, %ld failures\n", cases, failures);
	return failures != 0;
}
