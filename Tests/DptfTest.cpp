#include <assert.h>
#include <stdio.h>
#include "../Sensors/SMCDellSensors/Dptf.hpp"

using namespace Dptf;

static uint32_t celsius(uint32_t c) { return 2732 + c * 10; }

int main() {
	assert(normalizeMode(0) == Balance && normalizeMode(3) == Balance && normalizeMode(8) == Performance);
	assert(workloadLimits(Balance, Light).pl1 == 15000 && workloadLimits(Balance, Active).pl1 == 35000);
	assert(workloadLimits(Balance, Active).pl2 == 64000 && workloadLimits(Balance, Sustained).pl2 == 55000);
	assert(workloadLimits(Performance, Light).pl1 == 27000 && workloadLimits(Performance, Sustained).pl2 == 60000);
	assert(workloadLimits(Cool, Sustained).pl1 == 13000 && workloadLimits(Quiet, Active).pl2 == 15000);

	// temperature rules; CPU, skin, memory, SSD are independent and the lowest wins
	uint32_t t[SensorCount] {celsius(40), celsius(40), celsius(40), celsius(50)};
	assert(thermalTarget(Balance, t) == 35000);
	t[Skin] = celsius(64);
	assert(thermalTarget(Balance, t) == 35000);
	t[Skin] = 3382;
	assert(thermalTarget(Balance, t) == 15000 && thermalTarget(Performance, t) == 35000);
	t[Memory] = 3312;
	assert(thermalTarget(Balance, t) == 13000);
	t[Cpu] = 3722;
	assert(thermalTarget(Balance, t) == 5000);
	uint32_t q[SensorCount] {3252, celsius(40), celsius(40), celsius(50)};
	assert(thermalTarget(Quiet, q) == 8000 && thermalTarget(Cool, q) == 5000);

	// 250 mW a second, both directions, never below the floor of the rule
	State s;
	s.load = Active;
	uint32_t cool[SensorCount] {celsius(40), celsius(40), celsius(40), celsius(50)};
	assert(tick(s, Balance, cool).pl1 == 15250);
	for (int i = 0; i < 200; i++)
		tick(s, Balance, cool);
	assert(tick(s, Balance, cool).pl1 == 35000);
	uint32_t hot[SensorCount] {celsius(70), celsius(40), celsius(40), celsius(50)};
	assert(tick(s, Balance, hot).pl1 == 34750);
	for (int i = 0; i < 200; i++)
		tick(s, Balance, hot);
	assert(tick(s, Balance, hot).pl1 == 15000);

	// the light load cap applies at once
	s.thermalMw = 35000;
	s.load = Light;
	assert(tick(s, Balance, cool).pl1 == 15000);

	// failed sensors: fallback, then a ramp from it
	const uint32_t bads[] {0, 3000, 3500, 9999};
	for (uint32_t bad : bads) {
		uint32_t broken[SensorCount] {bad, celsius(40), celsius(40), celsius(50)};
		auto l = tick(s, Balance, broken);
		assert(l.pl1 == 13000 && l.pl2 == 25000 && s.thermalMw == 13000);
	}
	s.load = Active;
	assert(tick(s, Balance, cool).pl1 == 13250);

	// workload: idle stays light, load makes it active, then sustained, and 20 quiet seconds bring it back
	State w;
	for (int i = 0; i < 100; i++)
		updateLoad(w, 3000);
	assert(w.load == Light);
	int ticks = 0;
	while (w.load == Light && ticks < 100) {
		updateLoad(w, 25000);
		ticks++;
	}
	assert(w.load == Active && ticks < 10);
	for (uint32_t i = 0; i < SustainedTicks; i++)
		updateLoad(w, 25000);
	assert(w.load == Sustained);
	ticks = 0;
	while (w.load != Light && ticks < 200) {
		updateLoad(w, 2000);
		ticks++;
	}
	assert(w.load == Light && ticks >= static_cast<int>(LightTicks));

	// energy counter: 2^-14 J units, 15 W over one second, across the 32-bit wrap
	assert(powerMw(0, 15 << 14, 14, 1000) == 15000);
	assert(powerMw(0xFFFFFFFF - (5 << 14) + 1, 10 << 14, 14, 1000) == 15000);
	assert(powerMw(1, 2, 14, 0) == 0);

	// PL register: only the two limit fields change, units of 1/8 W
	uint64_t raw = 0x0042'80C8'00DD'8068ULL;
	uint64_t out = withLimits(raw, 3, {35000, 64000});
	assert((out & 0x7FFF) == 280 && ((out >> 32) & 0x7FFF) == 512);
	assert((out & ~(0x7FFFULL | (0x7FFFULL << 32))) == (raw & ~(0x7FFFULL | (0x7FFFULL << 32))));
	assert(limitsOf(out, 3).pl1 == 35000 && limitsOf(out, 3).pl2 == 64000);
	assert(locked(1ULL << 63) && !locked(raw));
	puts("Dptf: ok");
}
