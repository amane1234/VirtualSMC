//
//  SMCBatteryManager.cpp
//  SMCBatteryManager
//
//  Copyright © 2018 usrsse2. All rights reserved.
//

#include "BatteryManager.hpp"
#include <Headers/kern_time.hpp>

BatteryManager *BatteryManager::instance = nullptr;

OSDefineMetaClassAndStructors(BatteryManager, OSObject)

void BatteryManager::checkDevices() {
	if (timerEventSource == nullptr) {
		DBGLOG("bmgr", "WTF timerEventSource is null");
		return;
	}
	timerEventSource->cancelTimeout();

	DBGLOG("bmgr", "checkDevices");

	bool batteriesConnected = false;
	bool batteriesConnection[BatteryManagerState::MaxBatteriesSupported] {};
	bool calculatedACAdapterConnection[BatteryManagerState::MaxBatteriesSupported] {};
	bool allAverageRates = true;

	for (uint32_t i = 0; i < batteriesCount; i++) {
		batteriesConnected |= batteriesConnection[i] = batteries[i].updateStaticStatus(&calculatedACAdapterConnection[i]);
		allAverageRates = allAverageRates && batteries[i].averageRateAvailable;
	}
	quickPollDisabled = allAverageRates;

	bool externalPowerConnected = false;
	bool batteriesAreFull = false;
	if (batteriesConnected) {
		batteriesAreFull = true;
		for (uint32_t i = 0; i < batteriesCount; i++) {
			if (batteriesConnection[i]) {
				auto poll = atomic_load_explicit(&quickPoll, memory_order_acquire);
				// Every battery has to be refreshed, even when an earlier one is known not to be full
				bool full = batteries[i].updateRealTimeStatus(poll > 0);
				batteriesAreFull = batteriesAreFull && full;
			}
			if (!adapterCount && !externalPowerConnected)
				externalPowerConnected |= calculatedACAdapterConnection[i];
		}
	}

	// Adapters are read after the batteries, _BST is needed to judge a _PSR value following a wake
	IOSimpleLockLock(stateLock);
	const bool onBattery = sbat_on_battery(&state, batteriesConnection, batteriesCount);
	IOSimpleLockUnlock(stateLock);

	const bool ignoreAdapters = sbat_trust_ignore(&adapterTrust, onBattery);
	bool adapterReported = false;
	for (uint32_t i = 0; i < adapterCount; i++)
		adapterReported |= adapters[i].updateStatus(ignoreAdapters);
	sbat_trust_update(&adapterTrust, adapterReported, onBattery, atomic_load_explicit(&quickPoll, memory_order_acquire) == 0);
	externalPowerConnected |= adapterReported && !ignoreAdapters;

	// Safe to assume without batteries you need AC
	if (!batteriesConnected)
		externalPowerConnected = true;

	if (!initialCheckDevices || externalPowerConnected != prevExternalPowerConnected) {
		externalPowerNotify(externalPowerConnected);
		prevExternalPowerConnected = externalPowerConnected;
	}
	DBGLOG("bmgr", "status batteriesConnected %d externalPowerConnected %d batteriesAreFull %d", batteriesConnected, externalPowerConnected, batteriesAreFull);

	if (decrementQuickPoll()) {
		DBGLOG("bmgr", "quick poll");
		timerEventSource->setTimeoutMS(ACPIBattery::QuickPollInterval);
	} else {
		auto delay = sbat_poll_delay_ms(getCurrentTimeNs(), lastAccess);
		DBGLOG("bmgr", "normal poll in %u ms", delay);
		timerEventSource->setTimeoutMS(delay);
	}
}

void BatteryManager::externalPowerNotify(bool status) {
	IOPMrootDomain *rd = IOACPIPlatformDevice::getPMRootDomain();
	if (!rd)
		return;
	rd->receivePowerNotification(kIOPMSetACAdaptorConnected | (kIOPMSetValue * status));
}

bool BatteryManager::decrementQuickPoll() {
	do {
		auto poll = atomic_load_explicit(&quickPoll, memory_order_acquire);
		if (poll <= 0)
			return false;

		if (atomic_compare_exchange_strong_explicit(&quickPoll, &poll, poll - 1, memory_order_release, memory_order_relaxed))
			return true;
	} while (1);
}

uint32_t BatteryManager::notificationQuickPollCount() {
	IOSimpleLockLock(stateLock);
	auto count = sbat_quick_poll_count(&state, batteriesCount);
	IOSimpleLockUnlock(stateLock);
	return count;
}

bool BatteryManager::findBatteries() {
	batteriesCount = 0;
	auto iterator = IORegistryIterator::iterateOver(gIOACPIPlane, kIORegistryIterateRecursively);
	auto pnp = OSString::withCString(ACPIBattery::PnpDeviceIdBattery);
	if (iterator) {
		while (auto entry = iterator->getNextObject()) {
			if (entry->compareName(pnp)) {
				if (batteriesCount >= BatteryManagerState::MaxBatteriesSupported)
					break;
				auto device = OSDynamicCast(IOACPIPlatformDevice, entry);
				if (device) {
					DBGLOG("bmgr", "found ACPI PNP battery %s", safeString(entry->getName()));
					batteries[batteriesCount] = ACPIBattery(device, batteriesCount, stateLock, &state.btInfo[batteriesCount]);
					batteryNotifiers[batteriesCount] = device->registerInterest(gIOGeneralInterest, acpiNotification, this);
					if (!batteryNotifiers[batteriesCount]) {
						SYSLOG("bmgr", "battery find is unable to register interest for battery notifications");
						batteriesCount = 0;
						break;
					}

					batteriesCount++;
				}
			}
		}
		iterator->release();
	} else {
		SYSLOG("bmgr", "battery find failed to iterate over acpi");
	}

	pnp->release();

	return batteriesCount > 0;
}

bool BatteryManager::findACAdapters() {
	adapterCount = 0;
	auto iterator = IORegistryIterator::iterateOver(gIOACPIPlane, kIORegistryIterateRecursively);
	auto pnp = OSString::withCString(ACPIACAdapter::PnpDeviceIdAcAdapter);
	if (iterator) {
		while (auto entry = iterator->getNextObject()) {
			if (entry->compareName(pnp)) {
				if (adapterCount >= BatteryManagerState::MaxAcAdaptersSupported)
					break;
				auto device = OSDynamicCast(IOACPIPlatformDevice, entry);
				if (device) {
					DBGLOG("bmgr", "found ACPI PNP adapter %s", safeString(entry->getName()));
					adapters[adapterCount] = ACPIACAdapter(device, adapterCount, stateLock, &state.acInfo[adapterCount]);
					adapterNotifiers[adapterCount] = device->registerInterest(gIOGeneralInterest, acpiNotification, this);
					if (!adapterNotifiers[adapterCount]) {
						SYSLOG("bmgr", "adapter find is unable to register interest for adapter notifications");
						adapterCount = 0;
						break;
					}

					adapterCount++;
				}
			}
		}
		iterator->release();
	} else {
		SYSLOG("bmgr", "adapter find failed to iterate over acpi");
	}

	pnp->release();

	return adapterCount > 0;
}

void BatteryManager::subscribe(PowerSourceInterestHandler h, void *t) {
	atomic_store_explicit(&handlerTarget, t, memory_order_release);
	atomic_store_explicit(&handler, h, memory_order_release);
}

IOReturn BatteryManager::acpiNotification(void *target, void *refCon, UInt32 messageType, IOService *provider, void *messageArgument, vm_size_t argSize) {
	if (messageType == kIOACPIMessageDeviceNotification) {
		DBGLOG("bmgr", "%s kIOACPIMessageDeviceNotification", safeString(provider->getName()));
		if (target == nullptr) {
			DBGLOG("bmgr", "target is null");
			return kIOReturnError;
		}
		
		auto self = OSDynamicCast(BatteryManager, reinterpret_cast<OSMetaClassBase*>(target));
		if (self == nullptr) {
			DBGLOG("bmgr", "target is not a BatteryManager");
			return kIOReturnError;
		}
		DBGLOG("bmgr", "%s received kIOACPIMessageDeviceNotification", safeString(provider->getName()));
		if (!BatteryManager::getShared()->quickPollDisabled)
			atomic_store_explicit(&self->quickPoll, self->notificationQuickPollCount(), memory_order_release);

		IOLockLock(self->mainLock);
		self->checkDevices();
		IOLockUnlock(self->mainLock);

		auto h = atomic_load_explicit(&self->handler, memory_order_acquire);
		if (h) h(atomic_load_explicit(&self->handlerTarget, memory_order_acquire));
	} else {
		DBGLOG("bmgr", "%s received %08X", safeString(provider->getName()), messageType);
	}
	return kIOReturnSuccess;
}

void BatteryManager::wake() {
	IOLockLock(mainLock);
	adapterTrust.suspect = true;
	checkDevices();
	IOLockUnlock(mainLock);

	auto h = atomic_load_explicit(&handler, memory_order_acquire);
	if (h) h(atomic_load_explicit(&handlerTarget, memory_order_acquire));

	timerEventSource->enable();
}

void BatteryManager::sleep() {
	timerEventSource->disable();
}


bool BatteryManager::probe() {
	bool success = true;
	IONotifier *staleNotifiers[BatteryManagerState::MaxBatteriesSupported + BatteryManagerState::MaxAcAdaptersSupported] {};
	size_t staleNotifiersCount = 0;

	IOLockLock(mainLock);
	if (!workloop) {
		DBGLOG("bmgr", "probing battery manager");

		// ACPI presence is a requirement, wait for it.
		auto dict = IOService::nameMatching("AppleACPIPlatformExpert");
		if (!dict) {
			SYSLOG("bmgr", "failed to create acpi matching dictionary");
			IOLockUnlock(mainLock);   // returning with it held deadlocked every later caller
			return false;
		}
		
#if __MAC_OS_X_VERSION_MIN_REQUIRED < __MAC_10_6
		auto acpi = IOService::waitForService(dict);
		if (acpi)
			acpi->retain();
#else
		auto acpi = IOService::waitForMatchingService(dict);
		dict->release();
#endif

		if (!acpi) {
			SYSLOG("bmgr", "failed to wait for acpi");
			IOLockUnlock(mainLock);
			return false;
		}

		acpi->release();

		workloop = IOWorkLoop::workLoop();
		timerEventSource = IOTimerEventSource::timerEventSource(this, [](OSObject *object, IOTimerEventSource *sender) {
			auto bm = OSDynamicCast(BatteryManager, object);
			if (bm) {
				IOLockLock(bm->mainLock);
				bm->checkDevices();
				IOLockUnlock(bm->mainLock);
			}
		});
		if (!timerEventSource || !workloop) {
			SYSLOG("bmgr", "failed to create workloop or timer event source");
			success = false;
		}

		if (success && workloop->addEventSource(timerEventSource) != kIOReturnSuccess) {
			SYSLOG("bmgr", "failed to add timer event source");
			success = false;
		}
		
		// timerEventSource must exist before adding ACPI notification handler
		if (success && (!findBatteries() || !findACAdapters())) {
			//FIXME: we should work with battery, but without adapter,
			// but we should guarantee that we find adapter if it exists
			SYSLOG("bmgr", "failed to find batteries or adapters!");
			success = false;
		}
		
		DBGLOG("bmgr", "found %u AC adapters and %u batteries", adapterCount, batteriesCount);

		if (!success) {
			OSSafeReleaseNULL(workloop);
			OSSafeReleaseNULL(timerEventSource);

			// The next probe registers for the notifications again
			for (auto &notifier : batteryNotifiers) {
				if (notifier)
					staleNotifiers[staleNotifiersCount++] = notifier;
				notifier = nullptr;
			}
			for (auto &notifier : adapterNotifiers) {
				if (notifier)
					staleNotifiers[staleNotifiersCount++] = notifier;
				notifier = nullptr;
			}
			batteriesCount = adapterCount = 0;
		}
	}
	IOLockUnlock(mainLock);

	// remove() waits for a running acpiNotification, which takes mainLock
	for (size_t i = 0; i < staleNotifiersCount; i++)
		staleNotifiers[i]->remove();

	return success;
}

void BatteryManager::start() {
	IOLockLock(mainLock);
	if (!initialCheckDevices) {
		checkDevices();
		initialCheckDevices = true;
	}
	IOLockUnlock(mainLock);
}

bool BatteryManager::batteriesConnected() {
	return sbat_batteries_connected(&state, batteriesCount);
}

bool BatteryManager::adaptersConnected() {
	return sbat_adapters_connected(&state, batteriesCount, adapterCount);
}

void BatteryManager::createShared() {
	if (instance)
		PANIC("bmgr", "attempted to allocate battery manager again");
	instance = new BatteryManager;
	if (!instance)
		PANIC("bmgr", "failed to allocate battery manager");
	instance->mainLock = IOLockAlloc();
	if (!instance->mainLock)
		PANIC("bmgr", "failed to allocate main battery manager lock");
	instance->stateLock = IOSimpleLockAlloc();
	if (!instance->stateLock)
		PANIC("bmgr", "failed to allocate state battery manager lock");

	atomic_init(&instance->quickPoll, 0);
	atomic_init(&instance->handlerTarget, nullptr);
	atomic_init(&instance->handler, nullptr);
}

