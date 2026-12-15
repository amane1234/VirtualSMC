// Compares SMCSuperIOCoreRust with the C++ it replaced (SuperIOReference.hpp).
//   make -C Tests test_superio [CASES=n]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include "../Sensors/SMCSuperIO/kern_ssio_core.h"
#include "SuperIOReference.hpp"

static uint64_t rngState = 0x9E3779B97F4A7C15ull;
static uint32_t rnd() {
	rngState ^= rngState << 13; rngState ^= rngState >> 7; rngState ^= rngState << 17;
	return (uint32_t)(rngState >> 16);
}
static long failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { if (failures++ < 20) { printf("FAIL %s: ", #cond); printf(__VA_ARGS__); printf("\n"); } } } while (0)

static const uint8_t TACH_D0[] = { 36, 38, 30, 8, 10 };
static const uint8_t TACH_D1[] = { 37, 39, 31, 9, 11 };
static const uint8_t TACH_D2[] = { 5, 6, 7, 23, 15 };

int main() {
	long cases = getenv("CASES") ? atol(getenv("CASES")) : 20000;

	for (int h = 0; h < 256; h++) for (int l = 0; l < 256; l++)
		CHECK(ssio_fintek_tach(h, l) == ref::fintek(h, l), "fintek %d %d", h, l);
	for (int i = 0; i < 6; i++) for (int v = 0; v < 256; v++) for (int r = 0; r < 256; r++)
		CHECK(ssio_ite_tach8(i, v, r) == ref::ite8(i, v, r), "ite8 %d %d %d", i, v, r);
	for (int v = 0; v < 65536; v++)
		CHECK(ssio_ite_tach16(v) == ref::ite16(v), "ite16 %d", v);
	for (int v = 0; v < 256; v++) for (int c = 0; c < 256; c++) {
		float a = ssio_winbond_vrm_voltage(v, c), b = ref::winbondVrm(v, c);
		CHECK(memcmp(&a, &b, 4) == 0, "vrm %d %d", v, c);
	}

	for (long n = 0; n < cases * 10; n++) {
		ref::Tach t { rnd() % 4 == 0 ? rnd() : rnd() % 20, rnd() % 4 == 0 ? rnd() : rnd() % 20, rnd() % 3 ? 0 : (rnd() % 2 ? rnd() : rnd() % 100000), (bool)(rnd() & 1), (bool)(rnd() & 1) };
		if (t.div == 0) t.div = 1;
		uint16_t val = t.word ? rnd() : rnd() & 0xFF;
		CHECK(ssio_ec_generic_tach(val, t.word, t.inverse, t.mul, t.div, t.dividend) == ref::ecGeneric(val, t),
			  "ec val=%u word=%d inv=%d mul=%u div=%u dividend=%u", val, t.word, t.inverse, t.mul, t.div, t.dividend);
	}

	for (long n = 0; n < cases * 10; n++) {
		uint8_t in[5], counts[5], d0[5], d1[5], d2[5], out[5], outR[5];
		uint16_t rpm[5], rpmR[5];
		bool real = rnd() & 1;
		for (int i = 0; i < 5; i++) {
			in[i] = rnd();
			counts[i] = rnd() % 8 == 0 ? (rnd() % 2 ? 0xff : 0) : rnd();
			d0[i] = real ? TACH_D0[i] : rnd() % 64;
			d1[i] = real ? TACH_D1[i] : rnd() % 64;
			d2[i] = real ? TACH_D2[i] : rnd() % 64;
		}
		uint8_t cnt = rnd() % 6;
		memset(rpm, 0, sizeof rpm); memset(rpmR, 0, sizeof rpmR);
		ssio_winbond_tach(in, counts, d0, d1, d2, cnt, rpm, out);
		ref::winbond(in, counts, d0, d1, d2, cnt, rpmR, outR);
		CHECK(memcmp(rpm, rpmR, sizeof rpm) == 0 && memcmp(out, outR, 5) == 0, "winbond case %ld real=%d cnt=%d", n, real, cnt);
	}

	// curves: strings of the characters the parser cares about, then compute and the searches
	static const char alphabet[] = "0123456789,,,||| -+x\t\n";
	for (long n = 0; n < cases; n++) {
		std::string s;
		int len = rnd() % 60;
		bool numeric = rnd() % 2;
		for (int i = 0; i < len; i++) {
			s += numeric && rnd() % 2 ? "0123456789"[rnd() % 10] : alphabet[rnd() % (sizeof alphabet - 1)];
		}
		if (rnd() % 20 == 0) s += "99999999999999999999,5|7,99999999999999999999";
		uint16_t a[256], b[256];
		for (int i = 0; i < 256; i++) a[i] = b[i] = UINT16_MAX;
		if (rnd() % 4 == 0) { a[0] = b[0] = 0; a[255] = b[255] = 3315; }
		std::string copy = s;
		bool fa = ssio_curve_parse(a, s.c_str(), s.size());
		bool fb = ref::curveFromStr(b, &copy[0]);
		CHECK(fa == fb && memcmp(a, b, sizeof a) == 0, "parse '%s'", s.c_str());
		ssio_curve_compute(a);
		ref::computeCurve(b);
		CHECK(memcmp(a, b, sizeof a) == 0, "compute '%s'", s.c_str());
		CHECK(ssio_curve_min(a) == ref::getCurveMin(b) && ssio_curve_max(a) == ref::getCurveMax(b), "minmax '%s'", s.c_str());
		for (int k = 0; k < 6; k++) {
			uint16_t rpm = rnd() % 3 == 0 ? rnd() : rnd() % 4000;
			CHECK(ssio_curve_value(a, rpm) == ref::getCurveValue(b, rpm), "value %u '%s'", rpm, s.c_str());
		}
	}
	// random points straight into the arrays (no parser), including the largest values
	for (long n = 0; n < cases; n++) {
		uint16_t a[256], b[256];
		int pts = rnd() % 8;
		for (int i = 0; i < 256; i++) a[i] = UINT16_MAX;
		for (int p = 0; p < pts; p++) a[rnd() % 256] = rnd() % 5 == 0 ? rnd() : rnd() % 5000;
		memcpy(b, a, sizeof a);
		ssio_curve_compute(a); ref::computeCurve(b);
		CHECK(memcmp(a, b, sizeof a) == 0, "compute random %ld", n);
	}
	printf("%ld failures\n", failures);
	return failures != 0;
}
