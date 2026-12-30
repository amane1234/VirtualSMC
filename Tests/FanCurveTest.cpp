#include <assert.h>
#include <stdio.h>
#include "../Sensors/SMCDellSensors/FanCurve.hpp"

using namespace FanCurve;

int main() {
	assert(validSettings(65, 82));
	assert(!validSettings(0, 82) && !validSettings(65, 0) && !validSettings(82, 65) && !validSettings(65, 200));

	auto next = [](Zone z, int t) { return nextZone(z, t, 65, 82); };
	// unknown or absurd temperature, and hot: the firmware
	assert(next(Off, 0) == Bios && next(Low, -1) == Bios && next(Off, 200) == Bios && next(Off, 82) == Bios);
	// rising
	assert(next(Off, 64) == Off && next(Off, 65) == Low && next(Low, 81) == Low && next(Low, 82) == Bios);
	// falling, 5 degrees of hysteresis
	assert(next(Bios, 81) == Bios && next(Bios, 78) == Bios && next(Bios, 77) == Low);
	assert(next(Low, 61) == Low && next(Low, 60) == Off);
	assert(next(Bios, 62) == Low && next(Bios, 60) == Off);
	puts("FanCurve: ok");
}
