// The conversions of Sensors/SMCSuperIO (FintekDevice.cpp, ITEDevice.cpp, WinbondDevice.cpp, ECDeviceGeneric.cpp)
// as they were before SMCSuperIOCoreRust, with the register reads turned into arguments. Only that was changed.
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

namespace ref {

inline uint16_t fintek(uint8_t high, uint8_t low) {
	int16_t value = high << 8;
	value |= low;
	if (value > 0) {
		value = (value < 0x0fff) ? 1.5e6f / value : 0;
	}
	return value;
}

inline uint16_t ite8(uint8_t index, uint8_t valueByte, uint8_t divisorReg) {
	if (index > 2) return 0;
	uint16_t value = valueByte;
	uint8_t divisorByte = divisorReg & 0x7F;
	uint8_t divisorShift = (divisorByte >> (3 * index)) & 0x7;
	if (index == 2) {
		divisorShift = divisorShift == 0 ? 1 : 3;
	}
	uint8_t divisor = 1 << divisorShift;
	return value > 0 && value < 0xff ? 1.35e6f / (value * divisor) : 0;
}

inline uint16_t ite16(uint16_t value) {
	return value > 0x3f && value < 0xffff ? (1.35e6f + value) / (value * 2) : 0;
}

inline float winbondVrm(uint8_t raw, uint8_t vrmConfiguration) {
	float v = static_cast<float>(raw);
	if ((vrmConfiguration & 0x01) == 0) {
		return 0.016f * v;
	} else {
		return 0.00488f * v + 0.69f;
	}
}

inline uint64_t set_bit(uint64_t target, uint16_t bit, uint32_t value) {
	if (((value & 1) == value) && bit <= 63) {
		uint64_t mask = (1ULL << bit);
		return value > 0 ? target | mask : target & ~mask;
	}
	return value;
}

// updateTachometers: in = the 5 divisor registers; counts[i] is what readByte(WINBOND_TACHOMETER[i]) gives
inline void winbond(const uint8_t *in, const uint8_t *counts, const uint8_t *d0, const uint8_t *d1, const uint8_t *d2,
					uint8_t n, uint16_t *rpm, uint8_t *out) {
	uint64_t bits = 0;
	for (uint8_t i = 0; i < 5; i++) bits = (bits << 8) | in[i];
	uint64_t newBits = bits;
	for (uint8_t i = 0; i < n; i++) {
		uint8_t offset = (((bits >> d2[i]) & 1) << 2) | (((bits >> d1[i]) & 1) << 1) | ((bits >> d0[i]) & 1);
		uint8_t divisor = 1 << offset;
		uint8_t count = counts[i];
		if (count > 192 && offset < 7) {
			offset++;
		} else if (count < 96 && offset > 0) {
			offset--;
		}
		rpm[i] = (count < 0xff) ? 1.35e6f / (count * divisor) : 0;
		newBits = set_bit(newBits, d2[i], (offset >> 2) & 1);
		newBits = set_bit(newBits, d1[i], (offset >> 1) & 1);
		newBits = set_bit(newBits, d0[i], offset & 1);
	}
	for (int i = 4; i >= 0; i--) {
		out[i] = newBits & 0xff;
		newBits = newBits >> 8;
	}
}

struct Tach { uint32_t mul, div, dividend; bool inverse; bool word; };
inline uint16_t ecGeneric(uint16_t readValue, const Tach &t) {
	auto val = readValue;
	if (t.inverse)
		val = (t.word ? 0xFFFF : 0xFF) - val;
	auto r = val * t.mul / t.div;
	if (t.dividend != 0 && r != 0)
		return t.dividend / r;
	return r;
}

// ITEDevice.cpp
inline float lerp(float a, float b, float f) {
	return a * (1.0 - f) + (b * f);
}

inline uint16_t getCurveMin(const uint16_t *c) {
	for (int i = 0; i <= 255; ++i) {
		if (c[i] != UINT16_MAX)
			return c[i];
	}
	return 0;
}

inline uint16_t getCurveMax(const uint16_t *c) {
	for (int i = 255; i >= 0; --i) {
		if (c[i] != UINT16_MAX)
			return c[i];
	}
	return 0;
}

inline uint8_t getCurveValue(const uint16_t *c, uint16_t rpm) {
	for (int i = 0; i <= 255; ++i) {
		if (c[i] == UINT16_MAX)
			continue;
		if (c[i] >= rpm)
			return i;
	}
	for (int i = 255; i >= 0; --i) {
		if (c[i] != UINT16_MAX)
			return i;
	}
	return 255;
}

inline bool curveFromStr(uint16_t *c, char *str) {
	char *ptr, *split, *rpmS, *pwmS;
	uint8_t pwm;
	uint16_t rpm;
	bool foundPoint = false;
	while (true) {
		split = strsep(&str, "|");
		if (!split)
			break;
		rpmS = strsep(&split, ",");
		pwmS = strsep(&split, ",");
		if (!pwmS)
			continue;
		rpm = strtoul(rpmS, &ptr, 10);
		pwm = strtoul(pwmS, &ptr, 10);
		c[pwm] = rpm;
		foundPoint = true;
	}
	return foundPoint;
}

inline void computeCurve(uint16_t *c) {
	for (int i = 0; i <= 255; i++) {
		if (c[i] == UINT16_MAX)
			continue;
		for (int j = i + 1; j <= 255; j++) {
			if (c[j] == UINT16_MAX)
				continue;
			if (j == i + 1)
				break;
			for (int k = i + 1; k <= j; ++k) {
				c[k] = lerp(c[i], c[j], (float)(k - i) / (float)(j - i));
			}
			i = j - 1;
			break;
		}
	}
}

}
