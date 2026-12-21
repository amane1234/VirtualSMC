//
//  ITEDevice.cpp
//
//  Sensors implementation for ITE SuperIO device
//
//  Based on https://github.com/kozlek/HWSensors/blob/master/SuperIOSensors/IT87xxSensors.cpp
//  @author joedm.
//

#include <IOKit/IOLib.h>

#include "kern_ssio_core.h"
#include "ITEDevice.hpp"
#include "SMCSuperIO.hpp"
#include "Devices.hpp"

namespace ITE {
	uint16_t _pwmCurve[ITE_MAX_TACHOMETER_COUNT][256];
	uint8_t _fanControlIndex[ITE_MAX_TACHOMETER_COUNT];
	uint8_t _initialFanPwmControl[ITE_MAX_TACHOMETER_COUNT];
	uint8_t _initialFanOutputModeEnabled[ITE_MAX_TACHOMETER_COUNT];
	uint8_t _initialFanPwmControlExt[ITE_MAX_TACHOMETER_COUNT];
	bool _restoreDefaultFanPwmControlRequired[ITE_MAX_TACHOMETER_COUNT];
	bool _hasExtReg;
	bool _fanHidden[ITE_MAX_TACHOMETER_COUNT];

	// Chips with a separate 8-bit PWM duty register for every fan
	static constexpr const char *ITE_EXT_REG_MODELS[] {
		"ITE IT8613E", "ITE IT8620E", "ITE IT8625E", "ITE IT8628E", "ITE IT8631E", "ITE IT8638", "ITE IT8655E", "ITE IT8665E",
		"ITE IT8686E", "ITE IT8688E", "ITE IT8689E", "ITE IT8721F", "ITE IT8728F", "ITE IT8772E", "ITE IT8792E", "ITE IT8795E"
	};

	// Chips that have PWM control registers 4 to 6 at another place
	static constexpr const char *ITE_ALT_PWM_REG_MODELS[] { "ITE IT8625E", "ITE IT8665E" };

	template <size_t N>
	static bool isAnyOf(const char *name, const char *const (&models)[N]) {
		for (auto model : models)
			if (!strcmp(name, model))
				return true;
		return false;
	}

	uint16_t ITEDevice::tachometerRead8bit(uint8_t index) {
		if (index > 2) {
			// devices using this reading routine cannot have more than 3 fans
			return 0;
		}
		uint16_t value = readByte(ITE_FAN_TACHOMETER_REG[index]);
#if defined(SSIO_RUST)
		return ssio_ite_tach8(index, static_cast<uint8_t>(value), readByte(ITE_FAN_TACHOMETER_DIVISOR_REGISTER));
#else
		// bits 0-2 - FAN1, bits 3-5 - FAN2, bit 6 - FAN3, bit 7 - reserved
		uint8_t divisorByte = readByte(ITE_FAN_TACHOMETER_DIVISOR_REGISTER) & 0x7F;
		uint8_t divisorShift = (divisorByte >> (3 * index)) & 0x7;
		if (index == 2) {
			// bit 6: set -> divisor = 8, unset -> divisor = 2
			divisorShift = divisorShift == 0 ? 1 : 3;
		}
		uint8_t divisor = 1 << divisorShift;
		return value > 0 && value < 0xff ? 1.35e6f / (value * divisor) : 0;
#endif
	}

	uint16_t ITEDevice::tachometerRead(uint8_t index) {
		uint16_t value = readByte(ITE_FAN_TACHOMETER_REG[index]);
		value |= readByte(ITE_FAN_TACHOMETER_EXT_REG[index]) << 8;
#if defined(SSIO_RUST)
		return ssio_ite_tach16(value);
#else
		return value > 0x3f && value < 0xffff ? (1.35e6f + value) / (value * 2) : 0;
#endif
	}

	void ITEDevice::tachometerWrite(uint8_t index, uint8_t value, bool enabled) {
		if (enabled) {
			tachometerSaveDefault(index);

			if (index < 3 && !_initialFanOutputModeEnabled[index])
				writeByte(FAN_MAIN_CTRL_REG, readByte(FAN_MAIN_CTRL_REG) | (1 << index));

			if (_hasExtReg)
			{
				if (!strcmp(getModelName(), "ITE IT8689E"))
					writeByte(FAN_PWM_CTRL_REG[index], 0x7F);
				else
					writeByte(FAN_PWM_CTRL_REG[index], _initialFanPwmControl[index] & 0x7F);

				writeByte(FAN_PWM_CTRL_EXT_REG[index], value);
			}
			else
				writeByte(FAN_PWM_CTRL_REG[index], (value >> 1));

		} else
			tachometerRestoreDefault(index);
	}

	void ITEDevice::tachometerSaveDefault(uint8_t index) {
		if (!_restoreDefaultFanPwmControlRequired[index]) {
			_initialFanPwmControl[index] = readByte(FAN_PWM_CTRL_REG[index]);

			if (index < 3)
				_initialFanOutputModeEnabled[index] = (readByte(FAN_MAIN_CTRL_REG) & (1 << index)) != 0; // Save default control reg value.

			if (_hasExtReg)
				_initialFanPwmControlExt[index] = readByte(FAN_PWM_CTRL_EXT_REG[index]);

			_restoreDefaultFanPwmControlRequired[index] = true;
		}
	}

	void ITEDevice::tachometerRestoreDefault(uint8_t index) {
		if (_restoreDefaultFanPwmControlRequired[index]) {
			writeByte(FAN_PWM_CTRL_REG[index], _initialFanPwmControl[index]);

			if (index < 3) {
				uint8_t value = readByte(FAN_MAIN_CTRL_REG);

				bool isEnabled = (value & (1 << index)) != 0;
				if (isEnabled != _initialFanOutputModeEnabled[index])
					writeByte(FAN_MAIN_CTRL_REG, value ^ (1 << index));
			}

			if (_hasExtReg)
				writeByte(FAN_PWM_CTRL_EXT_REG[index], _initialFanPwmControlExt[index]);

			_restoreDefaultFanPwmControlRequired[index] = false;
		}
	}


	uint16_t ITEDevice::tachometerReadEC(uint8_t index) {
		uint16_t value = readByteEC(ITE_EC_FAN_TACHOMETER_REG[index]);
		value |= readByteEC(ITE_EC_FAN_TACHOMETER_EXT_REG[index]) << 8;
		// FIXME: Need to think on this calculation.
#if defined(SSIO_RUST)
		return ssio_ite_tach16(value);
#else
		return value > 0x3f && value < 0xffff ? (1.35e6f + value) / (value * 2) : 0;
#endif
	}

	float ITEDevice::voltageRead(uint8_t index) {
		uint8_t v = readByte(ITE_VOLTAGE_REG[index]);
		return static_cast<float>(v) * 0.012f;
	}

	float ITEDevice::voltageReadOld(uint8_t index) {
		uint8_t v = readByte(ITE_VOLTAGE_REG[index]);
		return static_cast<float>(v) * 0.016f;
	}

	uint8_t ITEDevice::readByte(uint8_t reg) {
		uint16_t address = getDeviceAddress();
		::outb(address + ITE_ADDRESS_REGISTER_OFFSET, reg);
		return ::inb(address + ITE_DATA_REGISTER_OFFSET);
	}
	
	void ITEDevice::writeByte(uint8_t reg, uint8_t value) {
		uint16_t address = getDeviceAddress();
		::outb(address + ITE_ADDRESS_REGISTER_OFFSET, reg);
		::outb(address + ITE_DATA_REGISTER_OFFSET, value);
	}

	uint8_t ITEDevice::readByteEC(uint16_t addr) {
		auto addrPort = getDevicePort();
		auto dataPort = addrPort + 1;

		::outb(addrPort, ITE_I2EC_D2ADR_REG);
		::outb(dataPort, ITE_I2EC_ADDR_H);
		::outb(addrPort, ITE_I2EC_D2DAT_REG);
		::outb(dataPort, (addr >> 8) & 0xFF);

		::outb(addrPort, ITE_I2EC_D2ADR_REG);
		::outb(dataPort, ITE_I2EC_ADDR_L);
		::outb(addrPort, ITE_I2EC_D2DAT_REG);
		::outb(dataPort, addr & 0xFF);

		::outb(addrPort, ITE_I2EC_D2ADR_REG);
		::outb(dataPort, ITE_I2EC_DATA);
		::outb(addrPort, ITE_I2EC_D2DAT_REG);
		return ::inb(dataPort);
	}

	void ITEDevice::writeByteEC(uint16_t addr, uint8_t value) {
		auto addrPort = getDevicePort();
		auto dataPort = addrPort + 1;

		::outb(addrPort, ITE_I2EC_D2ADR_REG);
		::outb(dataPort, ITE_I2EC_ADDR_H);
		::outb(addrPort, ITE_I2EC_D2DAT_REG);
		::outb(dataPort, (addr >> 8) & 0xFF);

		::outb(addrPort, ITE_I2EC_D2ADR_REG);
		::outb(dataPort, ITE_I2EC_ADDR_L);
		::outb(addrPort, ITE_I2EC_D2DAT_REG);
		::outb(dataPort, addr & 0xFF);

		::outb(addrPort, ITE_I2EC_D2ADR_REG);
		::outb(dataPort, ITE_I2EC_DATA);
		::outb(addrPort, ITE_I2EC_D2DAT_REG);
		::outb(dataPort, value);
	}

	float lerp(float a, float b, float f) {
		return a * (1.0 - f) + (b * f);
	}

	// Return 0 when the curve for this fan has no valid points at all, instead of reading
	// past the ends of the array.
	uint16_t getCurveMin(uint8_t index) {
#if defined(SSIO_RUST)
		return ssio_curve_min(_pwmCurve[index]);
#else
		for (int i = 0; i <= 255; ++i) {
			if (_pwmCurve[index][i] != UINT16_MAX)
				return _pwmCurve[index][i];
		}
		return 0;
#endif
	}

	uint16_t getCurveMax(uint8_t index) {
#if defined(SSIO_RUST)
		return ssio_curve_max(_pwmCurve[index]);
#else
		for (int i = 255; i >= 0; --i) {
			if (_pwmCurve[index][i] != UINT16_MAX)
				return _pwmCurve[index][i];
		}
		return 0;
#endif
	}

	// probably could do this better
	uint8_t getCurveValue(uint8_t index, uint16_t rpm) {
#if defined(SSIO_RUST)
		return ssio_curve_value(_pwmCurve[index], rpm);
#else
	  for (int i = 0; i <= 255; ++i) {
		if (_pwmCurve[index][i] == UINT16_MAX)
			continue;
		if (_pwmCurve[index][i] >= rpm)
			return i;
	  }
	  // No configured point covers the requested rpm (or the curve is empty). Find the
	  // highest configured pwm index directly rather than recursing through getCurveMax,
	  // which would recurse forever if the curve has no valid points at all.
	  for (int i = 255; i >= 0; --i) {
		  if (_pwmCurve[index][i] != UINT16_MAX)
			  return i;
	  }
	  return 255;
#endif
	}

	// Returns true if at least one valid (rpm, pwm) point was parsed from str.
	bool curveFromStr(uint8_t index, char* str) {
#if defined(SSIO_RUST)
		return ssio_curve_parse(_pwmCurve[index], str, strlen(str));
#else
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

			// RPM value can't be NULL, no need to check it
			if (!pwmS)
			  continue;

			rpm = strtoul(rpmS, &ptr, 10);
			pwm = strtoul(pwmS, &ptr, 10);

			_pwmCurve[index][pwm] = rpm;
			foundPoint = true;
		}

		return foundPoint;
#endif
	}

	void computeCurve(uint8_t index) {
#if defined(SSIO_RUST)
		ssio_curve_compute(_pwmCurve[index]);
#else
		for (int i = 0; i <= 255; i++) {
			if (_pwmCurve[index][i] == UINT16_MAX)
				continue;

			for (int j = i + 1; j <= 255; j++) {
				if (_pwmCurve[index][j] == UINT16_MAX)
					continue;

				// No points in between
				if (j == i + 1)
					break;

				// We have the 2 points now so lets interpolate in between them.
				for (int k = i + 1; k <= j ; ++k) {
					_pwmCurve[index][k] = lerp(_pwmCurve[index][i], _pwmCurve[index][j], (float)(k - i) / (float)(j - i));
				}

				i = j - 1;
				break;
			}
		}
#endif
	}

	void ITEDevice::updateTargets() {
		// Update target speeds
		for (uint8_t index = 0; index < getTachometerCount(); index++) {
			// Hidden fans have no keys and no curve
			if (_fanHidden[index])
				continue;

			bool manual = getManualValue(index) != 0;
			DBGLOG("ssio", "ITEDevice Fan %u RPM %d Manual %u", index, getTargetValue(index), manual);

			// Several fans may share one control, do not take it away from the one in manual mode
			bool controlInUse = false;
			for (uint8_t other = 0; !manual && other < getTachometerCount(); other++)
				controlInUse |= !_fanHidden[other] && _fanControlIndex[other] == _fanControlIndex[index] && getManualValue(other) != 0;

			if (!controlInUse)
				ITEDevice::tachometerWrite(_fanControlIndex[index], getCurveValue(index, getTargetValue(index)), manual);
		}
	}

	void ITEDevice::setupKeys(VirtualSMCAPI::Plugin &vsmcPlugin) {
		uint8_t fanCount = 0;

		for (uint8_t index = 0; index < getTachometerCount(); ++index) {
			char name[16];
			uint32_t tmp;
			IORegistryEntry *lpc;
			char *nameVal = NULL;

			lpc = smcSuperIO->getParentEntry(gIOServicePlane);

			// Skip hidden fans
			snprintf(name, sizeof(name), "fan%u-hide", index);
			_fanHidden[index] = WIOKit::getOSDataValue<uint8_t>(lpc, name, tmp);
			if (_fanHidden[index])
				continue;

			// Set control index
			snprintf(name, sizeof(name), "fan%u-control", index);
			if (WIOKit::getOSDataValue<uint8_t>(lpc, name, tmp) && tmp < getTachometerCount())
				_fanControlIndex[index] = tmp;
			else
				_fanControlIndex[index] = index;

			// Set default PWM values
			#if defined(SSIO_RUST)
			ssio_curve_reset(_pwmCurve[index]);
#else
			for (int i = 0; i < 256; ++i) _pwmCurve[index][i] = UINT16_MAX;
#endif

			// Set PWM curve
			snprintf(name, sizeof(name), "fan%u-pwm", index);
			auto nameP = lpc->getProperty(name);
			auto nameData = OSDynamicCast(OSData, nameP);

			bool haveCurve = false;
			if (nameData) {
				// getBytesNoCopy() is raw property data and is not guaranteed to be
				// NUL-terminated. STRDUP() relies on strlen() internally, which would
				// walk past the end of the buffer looking for a terminator that might
				// not be there. Copy the known length into an explicitly NUL-terminated
				// buffer instead.
				auto len = nameData->getLength();
				nameVal = static_cast<char *>(IOMalloc(len + 1));
				if (nameVal) {
					memcpy(nameVal, nameData->getBytesNoCopy(), len);
					nameVal[len] = '\0';
					haveCurve = curveFromStr(index, nameVal);
					IOFree(nameVal, len + 1);
					nameVal = nullptr;
				}
			}

			// Fall back to the default curve whenever the property is absent, empty,
			// or fails to parse into any valid point — an empty curve makes
			// getCurveValue() unable to terminate without a defined fallback point.
			if (!haveCurve) {
				_pwmCurve[index][0] = 0;
				_pwmCurve[index][255] = 3315;
			}
			computeCurve(index);

			setMinValue(index, getCurveMin(index));
			setMaxValue(index, getCurveMax(index));

			// Use fanCount for key names, they will still use the proper index.
			//
			// Current speed
			VirtualSMCAPI::addKey(KeyF0Ac(fanCount), vsmcPlugin.data,
				VirtualSMCAPI::valueWithFp(0, SmcKeyTypeFpe2, new TachometerKey(getSmcSuperIO(), this, index), SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_READ));

			// We must add keys in alphabetical order
			if (getLdn() != EC_ENDPOINT) {
				// Enable manual control
				VirtualSMCAPI::addKey(KeyF0Md(fanCount), vsmcPlugin.data,
				  VirtualSMCAPI::valueWithUint8(0, new ManualKey(getSmcSuperIO(), this, index), SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_READ));
			}
			// Min speed
			VirtualSMCAPI::addKey(KeyF0Mn(fanCount), vsmcPlugin.data,
				VirtualSMCAPI::valueWithFp(0, SmcKeyTypeFpe2, new MinKey(getSmcSuperIO(), this, index), SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_READ));
			// Max speed
			VirtualSMCAPI::addKey(KeyF0Mx(fanCount), vsmcPlugin.data,
				VirtualSMCAPI::valueWithFp(0, SmcKeyTypeFpe2, new MaxKey(getSmcSuperIO(), this, index), SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_READ));

			if (getLdn() != EC_ENDPOINT) {
				// Target speed
				VirtualSMCAPI::addKey(KeyF0Tg(fanCount), vsmcPlugin.data,
				  VirtualSMCAPI::valueWithFp(0, SmcKeyTypeFpe2, new TargetKey(getSmcSuperIO(), this, index), SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_READ));
			}

			fanCount++;
		}

		VirtualSMCAPI::addKey(KeyFNum, vsmcPlugin.data,
			VirtualSMCAPI::valueWithUint8(fanCount, nullptr, SMC_KEY_ATTRIBUTE_CONST | SMC_KEY_ATTRIBUTE_READ));
	}

	/**
	 *  Device factory helper
	 */
	SuperIODevice* ITEDevice::probePort(i386_ioport_t port, SMCSuperIO* sio) {
		enter(port);
		uint16_t id = listenPortWord(port, SuperIOChipIDRegister);
		DBGLOG("ssio", "ITEDevice probing device on 0x%04X, id=0x%04X", port, id);
		SuperIODevice *detectedDevice = createDeviceITE(id);
		if (detectedDevice) {
			uint16_t address = 0;
			uint8_t ldn = detectedDevice->getLdn();
			DBGLOG("ssio", "ITEDevice detected %s, starting address sanity checks on ldn 0x%02X", detectedDevice->getModelName(), ldn);
			if (ldn != EC_ENDPOINT) {
				selectLogicalDevice(port, detectedDevice->getLdn());
				IOSleep(10);
				activateLogicalDevice(port);
				address = listenPortWord(port, SuperIOBaseAddressRegister);
				IOSleep(10);
				uint16_t verifyAddress = listenPortWord(port, SuperIOBaseAddressRegister);
				IOSleep(10);

				if (address == 0) {
					DBGLOG("ssio", "ITEDevice address is spurious, retrying on alternate: address = 0x%04X, verifyAddress = 0x%04X", address, verifyAddress);
					address = listenPortWord(port, SuperIOBaseAltAddressRegister);
					IOSleep(10);
					verifyAddress = listenPortWord(port, SuperIOBaseAltAddressRegister);
					IOSleep(10);
				}

				if (address != verifyAddress || address < 0x100 || (address & 0xF007) != 0) {
					DBGLOG("ssio", "ITEDevice address verify check error: address = 0x%04X, verifyAddress = 0x%04X", address, verifyAddress);
					delete detectedDevice;
					leave(port);
					return nullptr;
				}
			}

			detectedDevice->initialize(address, port, sio);

			if (ldn == EC_ENDPOINT) {
				DBGLOG("ssio", "ITEDevice has EC %02X %02X %02X",
					   static_cast<ITEDevice *>(detectedDevice)->readByteEC(ITE_EC_GCTRL_BASE + ITE_EC_GCTRL_ECHIPID1),
					   static_cast<ITEDevice *>(detectedDevice)->readByteEC(ITE_EC_GCTRL_BASE + ITE_EC_GCTRL_ECHIPID2),
					   static_cast<ITEDevice *>(detectedDevice)->readByteEC(ITE_EC_GCTRL_BASE + ITE_EC_GCTRL_ECHIPVER));
			} else {
				if (isAnyOf(detectedDevice->getModelName(), ITE_EXT_REG_MODELS))
					_hasExtReg = true;
				if (isAnyOf(detectedDevice->getModelName(), ITE_ALT_PWM_REG_MODELS))
					lilu_os_memcpy(&FAN_PWM_CTRL_REG, &FAN_PWM_CTRL_REG_ALT, ITE_MAX_TACHOMETER_COUNT);
			}
		}
		leave(port);

		return detectedDevice;
	}

	/**
	 *  Device factory
	 */
	SuperIODevice* ITEDevice::detect(SMCSuperIO* sio) {
		SuperIODevice* dev = probePort(SuperIOPort2E, sio);
		if (dev != nullptr)
			return dev;
		return probePort(SuperIOPort4E, sio);
	}
	
} // namespace ITE
