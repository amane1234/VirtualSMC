//
//  FanCurve.hpp
//  SMCDellSensors
//
//  Temperature fan curve, free of kernel dependencies so that it can be tested on the host.
//

#ifndef FanCurve_hpp
#define FanCurve_hpp

namespace FanCurve {

enum Zone {
	Off,	// fan stopped
	Low,	// lowest speed
	Bios	// the firmware controls the fan
};

static constexpr int Hysteresis = 5;
static constexpr int MaxTemp = 127;

// Both thresholds are in degrees Celsius, 0 turns the curve off
inline bool validSettings(int low, int automatic) {
	return low > Hysteresis && automatic > low && automatic <= MaxTemp;
}

// temp <= 0 means "unknown", the firmware takes over
inline Zone nextZone(Zone zone, int temp, int low, int automatic) {
	if (temp <= 0 || temp > MaxTemp || temp >= automatic)
		return Bios;
	if (temp >= low)
		// Stay with the firmware until it cooled down by the hysteresis
		return zone == Bios && temp > automatic - Hysteresis ? Bios : Low;
	if (temp <= low - Hysteresis)
		return Off;
	// Inside the hysteresis band below the low threshold
	return zone == Off ? Off : Low;
}

}

#endif /* FanCurve_hpp */
