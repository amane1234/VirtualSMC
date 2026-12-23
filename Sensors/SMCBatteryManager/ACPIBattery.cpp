//
//  ACPIBattery.cpp
//  SMCBatteryManager
//
//  Copyright © 2018 usrsse2. All rights reserved.
//

#include "ACPIBattery.hpp"
#include <Headers/kern_util.hpp>
#include <Headers/kern_compat.hpp>

uint32_t ACPIBattery::getNumberFromArray(OSArray *array, uint32_t index) {
	auto number = OSDynamicCast(OSNumber, array->getObject(index));
	if (number)
		return number->unsigned32BitValue();
	return BatteryInfo::ValueUnknown;
}

void ACPIBattery::getStringFromArray(OSArray *array, uint32_t index, char *dst, uint32_t dstSize) {
	if (dstSize == 0)
		return;

	const char *src = nullptr;
	auto object = array->getObject(index);
	if (object) {
		if (auto data = OSDynamicCast(OSData, object)) {
			src = reinterpret_cast<const char *>(data->getBytesNoCopy());
			dstSize = min(dstSize - 1, data->getLength());
		} else if (auto string = OSDynamicCast(OSString, object)) {
			src = string->getCStringNoCopy();
			dstSize = min(dstSize - 1, string->getLength());
		}
	}

	if (src) {
		lilu_os_strncpy(dst, src, dstSize);
		dst[dstSize] = '\0';
	} else {
		dst[0] = '\0';
	}
}

bool ACPIBattery::getBatteryInfo(BatteryInfo &bi, bool extended) {
	OSObject *object = nullptr;
	if (device->evaluateObject(extended ? AcpiBatteryInformationEx : AcpiBatteryInformation, &object) != kIOReturnSuccess)
		return false;

	OSArray *info = OSDynamicCast(OSArray, object);
	if (!info) {
		OSSafeReleaseNULL(object);
		return false;
	}

	uint32_t numbers[SBAT_INFO_NUMBERS];
	for (uint32_t i = 0; i < SBAT_INFO_NUMBERS; i++)
		numbers[i] = getNumberFromArray(info, i);
	sbat_parse_info(&bi, numbers, extended);

	getStringFromArray(info, extended ? BIXModelNumber : BIFModelNumber, bi.deviceName, BatteryInfo::MaxStringLen);
	getStringFromArray(info, extended ? BIXSerialNumber : BIFSerialNumber, bi.serial, BatteryInfo::MaxStringLen);
	getStringFromArray(info, extended ? BIXBatteryType : BIFBatteryType, bi.batteryType, BatteryInfo::MaxStringLen);
	getStringFromArray(info, extended ? BIXOEMInformation : BIFOEMInformation, bi.manufacturer, BatteryInfo::MaxStringLen);

	info->release();

	if (supplementConfig < 0) {
		OSObject *supplement = nullptr;
		supplementConfig = 0;
		if (device->evaluateObject(AcpiBatteryInfoSup, &supplement) != kIOReturnSuccess) {
			DBGLOG("acpib", "supplement info not available");
		} else {
			OSArray *extra = OSDynamicCast(OSArray, supplement);
			if (extra) {
				uint32_t values[SBAT_SUP_NUMBERS];
				for (uint32_t i = 0; i < SBAT_SUP_NUMBERS; i++)
					values[i] = getNumberFromArray(extra, i);
				auto rejected = sbat_parse_supplement_info(&bi, values, &supplementConfig, &averageRateAvailable);
				for (uint32_t i = 0; i < SBAT_SUP_NUMBERS; i++)
					if (rejected & (1U << i))
						SYSLOG("acpib", "invalid supplement info element %u (%x)", i, values[i]);
			}
			OSSafeReleaseNULL(supplement);
		}
	}
	DBGLOG("acpib", "supplement config %x", supplementConfig);

	auto notes = sbat_finish_info(&bi, extended);
	if (notes & SBAT_INFO_MAH_NOT_MWH)
		SYSLOG("acpib", "battery %d reports mWh but uses mAh (%u)", id, bi.designCapacity);
	if (notes & SBAT_INFO_LOW_DESIGN)
		SYSLOG("acpib", "battery %d reports lower design capacity than maximum charged, now %u/%u", id,
			   bi.designCapacity, bi.state.lastFullChargeCapacity);

	DBGLOG("acpib", "battery %d cycle count %u full charge capacity %u", id, bi.cycle, bi.state.lastFullChargeCapacity);

	return true;
}

bool ACPIBattery::updateRealTimeStatus(bool quickPoll) {
	OSObject *acpi = nullptr;
	if (device->evaluateObject(AcpiBatteryStatus, &acpi) != kIOReturnSuccess) {
		//CHECKME: unsure why this should be done here, this may be a mistake
		// of the original implementation, in which case no code is to be run.
		IOSimpleLockLock(batteryInfoLock);
		batteryInfo->state.lastRemainingCapacity = batteryInfo->state.remainingCapacity;
		IOSimpleLockUnlock(batteryInfoLock);
		return false;
	}

	auto status = OSDynamicCast(OSArray, acpi);
	if (!status) {
		IOSimpleLockLock(batteryInfoLock);
		batteryInfo->connected = false;
		//CHECKME: unsure why this should be done here, this may be a mistake
		// of the original implementation, in which case no code is to be run.
		batteryInfo->state.lastRemainingCapacity = batteryInfo->state.remainingCapacity;
		IOSimpleLockUnlock(batteryInfoLock);
		SYSLOG("acpib", "error in ACPI data");
		OSSafeReleaseNULL(acpi);
		return false;
	}

	IOSimpleLockLock(batteryInfoLock);
	auto st = batteryInfo->state;
	IOSimpleLockUnlock(batteryInfoLock);

	if (supplementConfig > 0) {
		OSObject *supplement = nullptr;
		if (device->evaluateObject(AcpiBatteryStatusSup, &supplement) != kIOReturnSuccess) {
			DBGLOG("acpib", "supplement status not available");
		} else {
			OSArray *extra = OSDynamicCast(OSArray, supplement);
			if (extra) {
				uint32_t values[SBAT_SUP_NUMBERS];
				for (uint32_t i = 0; i < SBAT_SUP_NUMBERS; i++)
					values[i] = getNumberFromArray(extra, i);
				auto rejected = sbat_parse_supplement_status(&st, values, &supplementConfig, &averageRateAvailable);
				for (uint32_t i = 0; i < SBAT_SUP_NUMBERS; i++)
					if (rejected & (1U << i))
						SYSLOG("acpib", "invalid supplement status element %u (%u)", i, values[i]);
			}
		}
		// supplement is null when _BSS could not be evaluated (e.g. EC busy right after wake):
		// releasing it unconditionally was a kernel panic
		OSSafeReleaseNULL(supplement);
	}

	uint32_t bst[SBAT_BST_NUMBERS];
	for (uint32_t i = 0; i < SBAT_BST_NUMBERS; i++)
		bst[i] = getNumberFromArray(status, i);
	// Stored in the state below, which is published under batteryInfoLock (the battery manager's stateLock)
	auto notes = sbat_update_status(&st, bst, supplementConfig, quickPoll);
	if (notes & SBAT_STATUS_NO_CAPACITY)
		SYSLOG("acpib", "battery %d has no remaining capacity reported (%u)", id, bst[2]);
	if (st.bogus)
		SYSLOG("acpib", "bogus status data from battery %d (%x)", id, st.state);
	if (st.state & SBAT_BST_CRITICAL)
		DBGLOG("acpib", "battery %d is in critical state", id);
	DBGLOG("acpib", "battery %d state %x, needs stats update %d", id, st.state, st.needUpdate);

	acpi->release();

	IOSimpleLockLock(batteryInfoLock);
	batteryInfo->state = st;
	IOSimpleLockUnlock(batteryInfoLock);

	return (notes & SBAT_STATUS_FULL) != 0;
}

bool ACPIBattery::updateStaticStatus(bool *calculatedACAdapterConnection) {
	if (device == nullptr) {
		PANIC("acpib", "checkStatus found device to be null");
		return false;
	}

	UInt32 acpi = 0;
	if (device->evaluateInteger(AcpiStatus, &acpi) == kIOReturnSuccess) {
		DBGLOG("acpib", "return status %x", acpi);

		bool connected = (acpi & 0x10) ? true : false;
		IOSimpleLockLock(batteryInfoLock);
		if (connected == batteryInfo->connected && !batteryInfo->state.needUpdate) {
			// No status change, most likely, just continue
			if (calculatedACAdapterConnection)
				*calculatedACAdapterConnection = batteryInfo->state.calculatedACAdapterConnected;
			IOSimpleLockUnlock(batteryInfoLock);
		} else if (!connected) {
			// Disconnected, reset the state
			*batteryInfo = BatteryInfo{};
			IOSimpleLockUnlock(batteryInfoLock);
			// The next battery may be a different one, read its supplement info again
			supplementConfig = -1;
			averageRateAvailable = false;
			if (calculatedACAdapterConnection)
				*calculatedACAdapterConnection = false;
			DBGLOG("acpib", "battery %d disconnected", id);
		} else {
			// Connected, most expensive
			BatteryInfo old = *batteryInfo;
			IOSimpleLockUnlock(batteryInfoLock);

			BatteryInfo bi;
			sbat_prepare_refresh(&bi, &old, supplementConfig);
			if (!getBatteryInfo(bi, true) && !getBatteryInfo(bi, false)) {
				bi = BatteryInfo{};
				sbat_keep_supplement(&bi, &old, supplementConfig);
			}

			if (calculatedACAdapterConnection)
				*calculatedACAdapterConnection = bi.state.calculatedACAdapterConnected;

			IOSimpleLockLock(batteryInfoLock);
			*batteryInfo = bi;
			IOSimpleLockUnlock(batteryInfoLock);

			DBGLOG("acpib", "battery %d connected or updated -> %d", id, bi.connected);
		}

		return connected;
	}

	// Failure to obtain battery status, this is very bad
	IOSimpleLockLock(batteryInfoLock);
	batteryInfo->connected = false;
	batteryInfo->state.calculatedACAdapterConnected = false;
	if (calculatedACAdapterConnection) *calculatedACAdapterConnection = false;
	IOSimpleLockUnlock(batteryInfoLock);
	return false;
}
