//
//  SMCSMBusController.cpp
//  SMCBatteryManager
//
//  Copyright © 2018 usrsse2. All rights reserved.
//

#include <Headers/kern_compat.hpp>
#include <Headers/kern_api.hpp>
#include <stdatomic.h>
#include <Headers/kern_time.hpp>

#include <libkern/c++/OSContainers.h>
#include <IOKit/IOCatalogue.h>
#include <IOKit/IOTimerEventSource.h>

#include "SMCSMBusController.hpp"

extern _Atomic(bool) smc_battery_manager_started;

OSDefineMetaClassAndStructors(SMCSMBusController, IOSMBusController)

bool SMCSMBusController::init(OSDictionary *properties) {
	if (!IOSMBusController::init(properties)) {
		SYSLOG("smcbus", "parent initialisation failure");
		return false;
	}

	return true;
}

IOService *SMCSMBusController::probe(IOService *provider, SInt32 *score) {
	if (!IOSMBusController::probe(provider, score)) {
		SYSLOG("smcbus", "parent probe failure");
		return nullptr;
	}

	if (!BatteryManager::getShared()->probe()) {
		SYSLOG("smcbus", "BatteryManager probe failure");
		return nullptr;
	}

	return this;
}

bool SMCSMBusController::start(IOService *provider) {
	
	if (!smc_battery_manager_started) {
		DBGLOG("smcbus", "SMCBatteryManager is not available now, will check during next start attempt");
		return false;
	}
	
	DBGLOG("smcbus", "SMCBatteryManager is available, start SMCSMBusController");
	
	workLoop = IOWorkLoop::workLoop();
	if (!workLoop) {
		SYSLOG("smcbus", "createWorkLoop allocation failed");
		return false;
	}

	requestQueue = OSArray::withCapacity(0);
	if (!requestQueue) {
		SYSLOG("smcbus", "requestQueue allocation failure");
		OSSafeReleaseNULL(workLoop);
		return false;
	}
	
	timer = IOTimerEventSource::timerEventSource(this,
	[](OSObject *owner, IOTimerEventSource *) {
		auto ctrl = OSDynamicCast(SMCSMBusController, owner);
		if (ctrl) {
			ctrl->handleBatteryCommandsEvent();
		} else {
			SYSLOG("smcbus", "invalid owner passed to handleBatteryCommandsEvent");
		}
	});

	// Armed by startRequest() when a request is queued, which may happen as soon as the parent starts
	if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) {
		SYSLOG("smcbus", "failed to allocate normal timer event");
		OSSafeReleaseNULL(timer);
		OSSafeReleaseNULL(workLoop);
		OSSafeReleaseNULL(requestQueue);
		return false;
	}

	if (!IOSMBusController::start(provider)) {
		SYSLOG("smcbus", "parent start failed");
		workLoop->removeEventSource(timer);
		OSSafeReleaseNULL(timer);
		OSSafeReleaseNULL(workLoop);
		OSSafeReleaseNULL(requestQueue);
		return false;
	}

	setProperty("IOSMBusSmartBatteryManager", kOSBooleanTrue);
	setProperty("_SBS", 1, 32);
	registerService();

	BatteryManager::getShared()->start();
	
	PMinit();
	provider->joinPMtree(this);
	registerPowerDriver(this, smbusPowerStates, arrsize(smbusPowerStates));

	BatteryManager::getShared()->subscribe(handleACPINotification, this);
	
	return true;
}

void SMCSMBusController::stop(IOService *) {
	PANIC("smcbus", "called stop!!!");
}

// kern_sbat_core does not include Apple's headers and carries its own constants
static_assert(kSMBusManagerAddr == 0xa && kSMBusBatteryAddr == 0xb && kIOSMBusProtocolReadWord == 0x9 &&
			  kIOSMBusProtocolReadBlock == 0xb && kSMBusMaximumDataSize == SBAT_SMBUS_DATA, "SMBus constants");
static_assert(kMStateCmd == 0x01 && kMStateContCmd == 0x02 && kMACPresentBit == 0x0001 && kMPresentBatt_A_Bit == 0x0001 &&
			  kMChargingBatt_A_Bit == 0x0010, "SMBus manager constants");
static_assert(kBManufacturerAccessCmd == 0x00 && kBTemperatureCmd == 0x08 && kBVoltageCmd == 0x09 && kBCurrentCmd == 0x0a &&
			  kBAverageCurrentCmd == 0x0b && kBRemainingCapacityCmd == 0x0f && kBFullChargeCapacityCmd == 0x10 &&
			  kBRunTimeToEmptyCmd == 0x11 && kBAverageTimeToEmptyCmd == 0x12 && kBAverageTimeToFullCmd == 0x13 &&
			  kBBatteryStatusCmd == 0x16 && kBCycleCountCmd == 0x17 && kBDesignCapacityCmd == 0x18 &&
			  kBManufactureDateCmd == 0x1b && kBManufacturerNameCmd == 0x20 && kBDeviceNameCmd == 0x21 &&
			  kBManufacturerDataCmd == 0x23 && kBReadCellVoltage4Cmd == 0x3c && kBReadCellVoltage3Cmd == 0x3d &&
			  kBReadCellVoltage2Cmd == 0x3e && kBReadCellVoltage1Cmd == 0x3f && kBExtendedPFStatusCmd == 0x53 &&
			  kBExtendedOperationStatusCmd == 0x54 && kBAppleHardwareSerialCmd == 0x76 && kBPackReserveCmd == 0x8b &&
			  kBDesignCycleCount9CCmd == 0x9c, "SMBus battery commands");
static_assert(kBTerminateChargeAlarmBit == 0x4000 && kBTerminateDischargeAlarmBit == 0x0800 &&
			  kBInitializedStatusBit == 0x0080 && kBDischargingStatusBit == 0x0040 &&
			  kBFullyChargedStatusBit == 0x0020 && kBFullyDischargedStatusBit == 0x0010, "battery status bits");
static_assert(defaultBatteryCellVoltage == SBAT_CELL_VOLTAGE && sizeof(BatteryInfo::BatteryManufacturerData) == 10,
			  "battery constants");

IOSMBusStatus SMCSMBusController::startRequest(IOSMBusRequest *request) {
	DBGLOG("smcbus", "startRequest is called");

	auto result = IOSMBusController::startRequest(request);
	if (result != kIOSMBusStatusOK) {
		SYSLOG("smcbus", "parent startRequest failed with status = 0x%x", result);
		return result;
	}
	
	IOSMBusTransaction *transaction = request->transaction;

	if (transaction) {
		DBGLOG("smcbus", "startRequest is called, address = 0x%x, command = 0x%x, protocol = 0x%x, status = 0x%x, sendDataCount = 0x%x, receiveDataCount = 0x%x",
			   transaction->address, transaction->command, transaction->protocol, transaction->status, transaction->sendDataCount, transaction->receiveDataCount);

		transaction->status = kIOSMBusStatusOK;

		auto &bmgr = *BatteryManager::getShared();
		IOSimpleLockLock(bmgr.stateLock);
		auto count = sbat_smbus_reply(&bmgr.state, bmgr.batteriesCount, bmgr.adapterCount, transaction->address,
									  transaction->protocol, transaction->command, transaction->sendData,
									  transaction->sendDataCount, transaction->receiveData);
		IOSimpleLockUnlock(bmgr.stateLock);
		if (count >= 0)
			transaction->receiveDataCount = count;
	}

	if (!requestQueue->setObject(request)) {
		SYSLOG("smcbus", "startRequest failed to append a request");
		return kIOSMBusStatusUnknownFailure;
	}

	// Complete the request asynchronously. The timer used to re-arm itself every TimerTimeoutMs
	// forever, waking the CPU 10 times a second with an empty queue. Arm it once per batch:
	// re-arming on every request would push the completion back while requests keep arriving.
	if (!timerArmed) {
		if (timer->setTimeoutMS(RequestCompletionDelayMs) != kIOReturnSuccess) {
			SYSLOG("smcbus", "startRequest failed to arm the completion timer");
			// Drop the request again so it is not left in the queue without a pending completion
			requestQueue->removeObject(requestQueue->getCount() - 1);
			return kIOSMBusStatusUnknownFailure;
		}
		timerArmed = true;
	}

	IOSimpleLockLock(BatteryManager::getShared()->stateLock);
	BatteryManager::getShared()->lastAccess = getCurrentTimeNs();
	IOSimpleLockUnlock(BatteryManager::getShared()->stateLock);

	return result;
}

void SMCSMBusController::handleBatteryCommandsEvent() {
	// Clear first: completing a request can start the next transaction, which queues it and must
	// arm the timer again.
	timerArmed = false;

	// requestQueue contains objects owned by two parties:
	// 1. requestQueue itself, as the addition of any object retains it
	// 2. IOSMBusController, since it does not release the object after passing it
	// to us in OSMBusController::performTransactionGated.
	// OSArray::removeObject takes away our ownership, and then
	// IOSMBusController::completeRequest releases the request inside.

	while (requestQueue->getCount() != 0) {
		auto request = OSDynamicCast(IOSMBusRequest, requestQueue->getObject(0));
		requestQueue->removeObject(0);
		if (request != nullptr)
			completeRequest(request);
	}
}

IOReturn SMCSMBusController::handleACPINotification(void *target) {
	SMCSMBusController *self = static_cast<SMCSMBusController *>(target);
	if (self) {
		auto &bmgr = *BatteryManager::getShared();
		// TODO: when we have multiple batteries, handle insertion or removal of a single battery
		IOSimpleLockLock(bmgr.stateLock);
		bool batteriesConnected = bmgr.batteriesConnected();
		bool adaptersConnected = bmgr.adaptersConnected();
		self->prevBatteriesConnected = batteriesConnected;
		self->prevAdaptersConnected = adaptersConnected;
		IOSimpleLockUnlock(bmgr.stateLock);
		uint8_t data[] = {kBMessageStatusCmd, batteriesConnected};
		DBGLOG("smcbus", "sending kBMessageStatusCmd with data %x", data[1]);
		self->messageClients(kIOMessageSMBusAlarm, data, arrsize(data));
		return kIOReturnSuccess;
	}
	return kIOReturnBadArgument;
}

IOReturn SMCSMBusController::setPowerState(unsigned long state, IOService *device) {
	if (state) {
		DBGLOG("smcbus", "%s we are waking up", safeString(device->getName()));
		if (!BatteryManager::getShared()->quickPollDisabled)
			atomic_store_explicit(&BatteryManager::getShared()->quickPoll, BatteryManager::getShared()->notificationQuickPollCount(), memory_order_release);
		BatteryManager::getShared()->wake();
	} else {
		DBGLOG("smcbus", "%s we are sleeping", safeString(device->getName()));
		atomic_store_explicit(&BatteryManager::getShared()->quickPoll, 0, memory_order_release);
		BatteryManager::getShared()->sleep();
	}
	return kIOPMAckImplied;
}
