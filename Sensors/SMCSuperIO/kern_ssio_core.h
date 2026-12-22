//
//  kern_ssio_core.h
//  SMCSuperIO
//
//  The value conversions and the fan PWM curve of the SuperIO devices (the tachometer and voltage formulas of
//  FintekDevice, ITEDevice, WinbondDevice and ECDeviceGeneric, and the curve of ITEDevice), implemented in Rust
//  (SMCSuperIOCoreRust, linked as target/obj/ssio_core.o into the x86_64 slice). The 32-bit (ACID32) slice, and a
//  build with SSIO_RUST=NO, keep the C++ in the device files. Port I/O stays in C++. Tests/SuperIODiff.cpp
//  compares the two.
//

#ifndef kern_ssio_core_h
#define kern_ssio_core_h

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#if defined(__LP64__) && !defined(SSIO_RUST_NO)
#define SSIO_RUST 1
#endif

#if defined(SSIO_RUST)

#ifdef __cplusplus
extern "C" {
#endif

uint16_t ssio_fintek_tach(uint8_t high, uint8_t low);
uint16_t ssio_ite_tach8(uint8_t index, uint8_t value, uint8_t divisor_reg);
uint16_t ssio_ite_tach16(uint16_t value);
float ssio_winbond_vrm_voltage(uint8_t raw, uint8_t vrm_config);
uint16_t ssio_ec_generic_tach(uint16_t val, uint8_t is_word, uint8_t inverse, uint32_t mul, uint32_t div, uint32_t dividend);

/* bytes: the 5 divisor registers as read; new_bytes: the 5 registers to write; n tachometers (at most 5).
 * Every array has 5 entries, whatever n is */
void ssio_winbond_tach(const uint8_t *bytes, const uint8_t *counts, const uint8_t *bit0, const uint8_t *bit1,
					   const uint8_t *bit2, uint8_t n, uint16_t *rpm, uint8_t *new_bytes);

/* a curve is 256 uint16_t: index = pwm, value = rpm, UINT16_MAX = no point */
void ssio_curve_reset(uint16_t *curve);
bool ssio_curve_parse(uint16_t *curve, const char *str, size_t len);
void ssio_curve_compute(uint16_t *curve);
uint16_t ssio_curve_min(const uint16_t *curve);
uint16_t ssio_curve_max(const uint16_t *curve);
uint8_t ssio_curve_value(const uint16_t *curve, uint16_t rpm);

#ifdef __cplusplus
}
#endif

#endif /* SSIO_RUST */

#endif /* kern_ssio_core_h */
