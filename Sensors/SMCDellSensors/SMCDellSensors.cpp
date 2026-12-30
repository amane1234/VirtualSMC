//
//  SMCDellSensors.cpp
//  SMCDellSensors
//
//  Copyright © 2020 lvs1974. All rights reserved.
//

#include <VirtualSMCSDK/kern_vsmcapi.hpp>

#include "SMCDellSensors.hpp"
#include "KeyImplementations.hpp"
#include <Headers/plugin_start.hpp>
#include <Headers/kern_version.hpp>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <sys/sysctl.h>
#include <kern/clock.h>

#include "kern_hooks.hpp"

static constexpr uint32_t MsrRaplPowerUnit = 0x606;
static constexpr uint32_t MsrPkgPowerLimit = 0x610;
static constexpr uint32_t MsrPkgEnergyStatus = 0x611;
// MCHBAR copy of the package power limit, only read here
static constexpr uint32_t MchbarPkgPowerLimit = 0x59A0;

// debug.dptf_enable and debug.dptf_mode
static atomic_int dptfEnableSetting = 0;
static atomic_int dptfModeSetting = 0;

static int dptfSysctl SYSCTL_HANDLER_ARGS {
	bool isMode = arg2 != 0;
	auto &setting = isMode ? dptfModeSetting : dptfEnableSetting;
	int value = setting;
	int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr)
		return error;
	bool valid = value == 0 || value == 1 || (isMode && (value == Dptf::Cool || value == Dptf::Quiet || value == Dptf::Performance));
	if (!valid)
		return EINVAL;
	setting = value;
	return 0;
}

static SYSCTL_PROC(_debug, OID_AUTO, dptf_enable, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0,
	dptfSysctl, "I", "SMCDellSensors: 1 applies the DPTF power limits, 0 only observes");
static SYSCTL_PROC(_debug, OID_AUTO, dptf_mode, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 1,
	dptfSysctl, "I", "SMCDellSensors: 0 follows the firmware, 1 balance, 2 cool, 4 quiet, 8 performance");

OSDefineMetaClassAndStructors(SMCDellSensors, IOService)

bool SMCDellSensors::init(OSDictionary *properties) {
	if (!IOService::init(properties)) {
		return false;
	}

	if (!SMIMonitor::getShared())
		SMIMonitor::createShared();

	SMIMonitor::getShared()->fanMult = 1; //linux proposed to get nominal speed and if it high then change multiplier
	OSNumber * Multiplier = OSDynamicCast(OSNumber, properties->getObject("FanMultiplier"));
	if (Multiplier && Multiplier->unsigned32BitValue() > 0)
		SMIMonitor::getShared()->fanMult = Multiplier->unsigned32BitValue();
	OSNumber *fanLow = OSDynamicCast(OSNumber, properties->getObject("FanLowTemperature"));
	OSNumber *fanAuto = OSDynamicCast(OSNumber, properties->getObject("FanAutoTemperature"));
	if (fanLow && fanAuto) {
		SMIMonitor::getShared()->fanLowTemperature = fanLow->unsigned32BitValue();
		SMIMonitor::getShared()->fanAutoTemperature = fanAuto->unsigned32BitValue();
	}
	dptfEnableSetting = OSDynamicCast(OSBoolean, properties->getObject("DPTFEnable")) == kOSBooleanTrue;
	return true;
}

IOService *SMCDellSensors::probe(IOService *provider, SInt32 *score) {
	auto ptr = IOService::probe(provider, score);
	if (!ptr) {
		SYSLOG("sdell", "failed to probe the parent");
		return nullptr;
	}

	if (!SMIMonitor::getShared()->probe())
		return nullptr;

	auto fanCount = min(SMIMonitor::getShared()->fanCount, MaxIndexCount);
	VirtualSMCAPI::addKey(KeyFNum, vsmcPlugin.data,
		VirtualSMCAPI::valueWithUint8(fanCount, nullptr, SMC_KEY_ATTRIBUTE_CONST | SMC_KEY_ATTRIBUTE_READ));

	for (size_t i = 0; i < fanCount; i++) {
		VirtualSMCAPI::addKey(KeyF0Ac(i), vsmcPlugin.data, VirtualSMCAPI::valueWithFp(0, SmcKeyTypeFpe2, new F0Ac(i), SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_READ));
		VirtualSMCAPI::addKey(KeyF0Mn(i), vsmcPlugin.data, VirtualSMCAPI::valueWithFp(0, SmcKeyTypeFpe2, new F0Mn(i), SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_READ));
		VirtualSMCAPI::addKey(KeyF0Mx(i), vsmcPlugin.data, VirtualSMCAPI::valueWithFp(0, SmcKeyTypeFpe2, new F0Mx(i), SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_READ));
		VirtualSMCAPI::addKey(KeyF0Md(i), vsmcPlugin.data, VirtualSMCAPI::valueWithUint8(0, new F0Md(i), SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_READ));
		VirtualSMCAPI::addKey(KeyF0Tg(i), vsmcPlugin.data, VirtualSMCAPI::valueWithFp(0, SmcKeyTypeFpe2, new F0Tg(i), SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_READ));
	}
	VirtualSMCAPI::addKey(KeyFS__, vsmcPlugin.data,
		VirtualSMCAPI::valueWithUint16(0, new FS__(), SMC_KEY_ATTRIBUTE_WRITE | SMC_KEY_ATTRIBUTE_READ));

	OSArray* fanNames = OSDynamicCast(OSArray, getProperty("FanNames"));
	OSArray* stopFanOffsets = OSDynamicCast(OSArray, getProperty("StopFanOffsets"));
	char fan_name[DiagFunctionStrLen];

	for (unsigned int i = 0, cpu = 0; i < fanCount; i++) {
		FanTypeDescStruct	desc;
		FanInfo::SMMFanType type = SMIMonitor::getShared()->state.fanInfo[i].type;
		if (type == FanInfo::Unsupported) {
			auto auto_type = (cpu++ == 0) ? FanInfo::CPU : FanInfo::GPU;
			DBGLOG("sdell", "Fan type %d is unknown, auto assign value %d", type, auto_type);
			type = auto_type;
		}
		snprintf(fan_name, DiagFunctionStrLen, "Fan %u", i);
		if (fanNames && type < fanNames->getCount()) {
			OSString* name = OSDynamicCast(OSString, fanNames->getObject(type));
			if (name)
				lilu_os_strncpy(fan_name, name->getCStringNoCopy(), DiagFunctionStrLen);
		}
		if (stopFanOffsets && i < stopFanOffsets->getCount()) {
			OSNumber* offset = OSDynamicCast(OSNumber, stopFanOffsets->getObject(i));
			if (offset)
				SMIMonitor::getShared()->state.fanInfo[i].stopOffset = offset->unsigned32BitValue();
		}
		lilu_os_strncpy(desc.strFunction, fan_name, DiagFunctionStrLen);
		VirtualSMCAPI::addKey(KeyF0ID(i), vsmcPlugin.data, VirtualSMCAPI::valueWithData(
			reinterpret_cast<const SMC_DATA *>(&desc), sizeof(desc), SmcKeyTypeFds, nullptr, SMC_KEY_ATTRIBUTE_CONST | SMC_KEY_ATTRIBUTE_READ));
	}

	auto tempCount = min(SMIMonitor::getShared()->tempCount, MaxIndexCount);
	// There may be several sensors of the same type, each needs its own key
	size_t typeCount[TempInfo::Last] {};
	for (size_t i = 0; i < tempCount; i++) {
		TempInfo::SMMTempSensorType type = SMIMonitor::getShared()->state.tempInfo[i].type;
		if (type <= TempInfo::Unsupported || type >= TempInfo::Last) {
			DBGLOG("sdell", "Temp sensor type %d is unknown, auto assign value %d", type, SMIMonitor::getShared()->state.tempInfo[i].index);
			type = static_cast<TempInfo::SMMTempSensorType>(SMIMonitor::getShared()->state.tempInfo[i].index);
		}

		switch (type)
		{
		case TempInfo::CPU:
			DBGLOG("sdell", "CPU Proximity sensor is handled by SMCProcessor plugin");
			break;
		case TempInfo::GPU:
			VirtualSMCAPI::addKey(KeyTG0P(typeCount[TempInfo::GPU]++), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TG0P(i),
				SMC_KEY_ATTRIBUTE_WRITE|SMC_KEY_ATTRIBUTE_READ));
			break;
		case TempInfo::Memory:
			VirtualSMCAPI::addKey(KeyTm0P(typeCount[TempInfo::Memory]++), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new Tm0P(i),
				SMC_KEY_ATTRIBUTE_WRITE|SMC_KEY_ATTRIBUTE_READ));
			break;
		case TempInfo::Misc:
			VirtualSMCAPI::addKey(KeyTN0P(typeCount[TempInfo::Misc]++), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TN0P(i),
				SMC_KEY_ATTRIBUTE_WRITE|SMC_KEY_ATTRIBUTE_READ));
			break;
		case TempInfo::Ambient:
			VirtualSMCAPI::addKey(KeyTA0P(typeCount[TempInfo::Ambient]++), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TA0P(i),
				SMC_KEY_ATTRIBUTE_WRITE|SMC_KEY_ATTRIBUTE_READ));
			break;
		case TempInfo::Other:
			VirtualSMCAPI::addKey(KeyTW0P(typeCount[TempInfo::Other]++), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TW0P(i),
				SMC_KEY_ATTRIBUTE_WRITE|SMC_KEY_ATTRIBUTE_READ));
			break;
		default:
			DBGLOG("sdell", "Temp sensor type %d is unsupported", type);
			break;
		}
	}

	qsort(const_cast<VirtualSMCKeyValue *>(vsmcPlugin.data.data()), vsmcPlugin.data.size(), sizeof(VirtualSMCKeyValue), VirtualSMCKeyValue::compare);

	return this;
}

bool SMCDellSensors::start(IOService *provider) {
	if (!IOService::start(provider)) {
		SYSLOG("sdell", "failed to start the parent");
		return false;
	}

	setProperty("VersionInfo", kextVersion);

	notifier = registerSleepWakeInterest(IOSleepHandler, this);
	if (notifier == NULL) {
		SYSLOG("sdell", "failed to register sleep/wake interest");
		return false;
	}
	
	if (!eventTimer) {
		if (!workLoop)
			workLoop = IOWorkLoop::workLoop();

		if (workLoop) {
			eventTimer = IOTimerEventSource::timerEventSource(workLoop,
			[](OSObject *owner, IOTimerEventSource *) {
				SMIMonitor::getShared()->handlePowerOn();
			});

			if (eventTimer) {
				IOReturn result = workLoop->addEventSource(eventTimer);
				if (result != kIOReturnSuccess) {
					SYSLOG("sdell", "SMCDellSensors addEventSource failed");
					OSSafeReleaseNULL(eventTimer);
				}
			}
			else
				SYSLOG("sdell", "SMCDellSensors timerEventSource failed");
		}
		else
			SYSLOG("sdell", "SMCDellSensors IOService instance does not have workLoop");
	}

	SMIMonitor::getShared()->start();
	startDptf();

	PMinit();
	provider->joinPMtree(this);
	registerPowerDriver(this, powerStates, arrsize(powerStates));

	vsmcNotifier = VirtualSMCAPI::registerHandler(vsmcNotificationHandler, this);
	return vsmcNotifier != nullptr;
}

bool SMCDellSensors::vsmcNotificationHandler(void *sensors, void *refCon, IOService *vsmc, IONotifier *notifier) {
	if (sensors && vsmc) {
		DBGLOG("sdell", "got vsmc notification");
		auto &plugin = static_cast<SMCDellSensors *>(sensors)->vsmcPlugin;
		auto ret = vsmc->callPlatformFunction(VirtualSMCAPI::SubmitPlugin, true, sensors, &plugin, nullptr, nullptr);
		if (ret == kIOReturnSuccess) {
			DBGLOG("sdell", "submitted plugin");
			return true;
		} else if (ret != kIOReturnUnsupported) {
			SYSLOG("sdell", "plugin submission failure %X", ret);
		} else {
			DBGLOG("sdell", "plugin submission to non vsmc");
		}
	} else {
		SYSLOG("sdell", "got null vsmc notification");
	}
	return false;
}

void SMCDellSensors::stop(IOService *provider) {
	PANIC("sdell", "called stop!!!");
}

IOReturn SMCDellSensors::setPowerState(unsigned long state, IOService *whatDevice){
	DBGLOG("sdell", "changing power state to %lu", state);
	return kIOPMAckImplied;
}

IOReturn SMCDellSensors::IOSleepHandler(void *target, void *, UInt32 messageType, IOService *provider, void *messageArgument, vm_size_t)
{
	sleepWakeNote *swNote = (sleepWakeNote *)messageArgument;

	if (messageType != kIOMessageSystemWillSleep &&
		messageType != kIOMessageSystemHasPoweredOn &&
		messageType != kIOMessageSystemWillNotSleep &&
		messageType != kIOMessageSystemWillPowerOff &&
		messageType != kIOMessageSystemWillRestart) {
		return kIOReturnUnsupported;
	}

	DBGLOG("sdell", "IOSleepHandler message type = 0x%x", messageType);

	swNote->returnValue = 0;
	acknowledgeSleepWakeNotification(swNote->powerRef);

	auto that = OSDynamicCast(SMCDellSensors, reinterpret_cast<SMCDellSensors*>(target));

	if (messageType == kIOMessageSystemWillSleep || messageType == kIOMessageSystemWillPowerOff || messageType == kIOMessageSystemWillRestart) {
		if (that && that->eventTimer)
			that->eventTimer->cancelTimeout();
		if (that && that->dptfTimer) {
			that->dptfSleeping = true;
			that->dptfTimer->cancelTimeout();
		}
		SMIMonitor::getShared()->handlePowerOff();
	} else if (messageType == kIOMessageSystemHasPoweredOn || messageType == kIOMessageSystemWillNotSleep) {
		auto that = OSDynamicCast(SMCDellSensors, reinterpret_cast<SMCDellSensors*>(target));
		if (that && that->eventTimer)
			that->eventTimer->setTimeoutMS(10000);
		else
			SMIMonitor::getShared()->handlePowerOn();
		if (that && that->dptfTimer) {
			that->dptfReset = true;
			that->dptfSleeping = false;
			that->dptfTimer->setTimeoutMS(DptfWakeDelayMs);
		}
	}

	return kIOReturnSuccess;
}

static IOMemoryMap *mapPowerLimitMmio() {
	auto matching = IOService::serviceMatching("IOPCIDevice");
	auto iterator = matching ? IOService::getMatchingServices(matching) : nullptr;
	OSSafeReleaseNULL(matching);
	if (!iterator)
		return nullptr;

	uint64_t base = 0;
	while (auto object = iterator->getNextObject()) {
		auto device = OSDynamicCast(IOPCIDevice, object);
		if (device && !device->getBusNumber() && !device->getDeviceNumber() && !device->getFunctionNumber()) {
			uint32_t low = device->configRead32(0x48), high = device->configRead32(0x4C);
			if (low & 1)
				base = (static_cast<uint64_t>(high) << 32 | low) & 0x7FFFFF8000ULL;
			break;
		}
	}
	iterator->release();
	if (!base)
		return nullptr;

	auto descriptor = IOMemoryDescriptor::withPhysicalAddress(base + MchbarPkgPowerLimit, sizeof(uint64_t), kIODirectionIn);
	if (!descriptor)
		return nullptr;
	auto map = descriptor->map(kIOMapInhibitCache);
	descriptor->release();
	return map;
}

void SMCDellSensors::startDptf() {
	auto matching = IOService::serviceMatching("IOACPIPlatformDevice");
	auto iterator = matching ? IOService::getMatchingServices(matching) : nullptr;
	OSSafeReleaseNULL(matching);
	if (iterator) {
		static constexpr const char *sensorNames[Dptf::Cpu] {"TSKN", "TMEM", "NGFF"};
		while (auto object = iterator->getNextObject()) {
			auto device = OSDynamicCast(IOACPIPlatformDevice, object);
			if (!device)
				continue;
			if (!ietm && !strcmp(device->getName(), "IETM")) {
				device->retain();
				ietm = device;
			}
			for (size_t i = 0; i < arrsize(sensorNames); i++) {
				if (!thermalSensors[i] && !strcmp(device->getName(), sensorNames[i])) {
					device->retain();
					thermalSensors[i] = device;
				}
			}
		}
		iterator->release();
	}

	// The limits are only right for the boards they were taken from, the firmware says which one this is
	bool matches = false;
	if (ietm && thermalSensors[Dptf::Skin] && thermalSensors[Dptf::Memory] && thermalSensors[Dptf::Ssd]) {
		OSObject *result = nullptr;
		if (ietm->evaluateObject("GDDV", &result) == kIOReturnSuccess) {
			auto package = OSDynamicCast(OSArray, result);
			auto data = package ? OSDynamicCast(OSData, package->getObject(0)) : nullptr;
			matches = data && data->getLength() == DptfGddvLength;
		}
		OSSafeReleaseNULL(result);
	}

	if (!matches || !workLoop) {
		setProperty("DPTF-Status", matches ? "no work loop" : "no matching firmware tables");
		return;
	}

	dptfTimer = IOTimerEventSource::timerEventSource(this,
		[](OSObject *owner, IOTimerEventSource *) {
			auto that = OSDynamicCast(SMCDellSensors, owner);
			if (that)
				that->dptfTick();
		});
	if (!dptfTimer || workLoop->addEventSource(dptfTimer) != kIOReturnSuccess) {
		SYSLOG("sdell", "DPTF timer setup failed");
		OSSafeReleaseNULL(dptfTimer);
		return;
	}

	mmioLimit = mapPowerLimitMmio();
	sysctl_register_oid(&sysctl__debug_dptf_enable);
	sysctl_register_oid(&sysctl__debug_dptf_mode);
	setProperty("DPTF-Status", "running");
	// The first seconds of boot are not a workload to judge
	dptfTimer->setTimeoutMS(DptfWakeDelayMs);
}

void SMCDellSensors::dptfTick() {
	// The sleep handler rearms the timer after wake
	if (dptfSleeping)
		return;
	if (atomic_exchange_explicit(&dptfReset, false, memory_order_acq_rel)) {
		dptfState = {};
		energyValid = false;
	}

	uint32_t temps[Dptf::SensorCount] {};
	for (size_t i = 0; i < arrsize(thermalSensors); i++) {
		UInt32 value = 0;
		if (thermalSensors[i]->evaluateInteger("_TMP", &value) == kIOReturnSuccess)
			temps[i] = value;
	}
	int cpu = SMIMonitor::getShared()->cpuTemperature();
	if (cpu > 0)
		temps[Dptf::Cpu] = 2732 + cpu * 10;

	uint64_t units = rdmsr64(MsrRaplPowerUnit);
	uint32_t powerShift = units & 0xF, energyShift = (units >> 8) & 0x1F;

	uint32_t energy = static_cast<uint32_t>(rdmsr64(MsrPkgEnergyStatus));
	uint64_t now = mach_absolute_time(), elapsed = 0;
	uint32_t power = 0;
	if (energyValid) {
		absolutetime_to_nanoseconds(now - lastEnergyTime, &elapsed);
		power = Dptf::powerMw(lastEnergy, energy, energyShift, static_cast<uint32_t>(elapsed / 1000000));
		Dptf::updateLoad(dptfState, power);
	}
	lastEnergy = energy;
	lastEnergyTime = now;
	energyValid = true;

	uint32_t mode = dptfModeSetting;
	if (!mode) {
		OSObject *result = nullptr;
		if (ietm->evaluateObject("ODVP", &result) == kIOReturnSuccess) {
			auto package = OSDynamicCast(OSArray, result);
			auto number = package ? OSDynamicCast(OSNumber, package->getObject(3)) : nullptr;
			if (number)
				mode = number->unsigned32BitValue();
		}
		OSSafeReleaseNULL(result);
	}
	mode = Dptf::normalizeMode(mode);
	auto limits = Dptf::tick(dptfState, mode, temps);

	uint64_t raw = rdmsr64(MsrPkgPowerLimit);
	bool locked = Dptf::locked(raw);
	if (dptfEnableSetting && !locked) {
		if (!limitApplied) {
			savedLimit = raw;
			limitApplied = true;
		}
		// Also puts the limits back after the firmware or another tool changed them
		uint64_t wanted = Dptf::withLimits(raw, powerShift, limits);
		if (wanted != raw)
			wrmsr64(MsrPkgPowerLimit, wanted);
	} else if (limitApplied && !locked) {
		wrmsr64(MsrPkgPowerLimit, Dptf::withLimits(raw, powerShift, Dptf::limitsOf(savedLimit, powerShift)));
		limitApplied = false;
	}

	setProperty("DPTF-Enabled", limitApplied ? 1 : 0, 32);
	setProperty("DPTF-Mode", mode, 32);
	setProperty("DPTF-Load", dptfState.load, 32);
	setProperty("DPTF-PowerMw", power, 32);
	setProperty("DPTF-SkinTemp", temps[Dptf::Skin], 32);
	setProperty("DPTF-MemoryTemp", temps[Dptf::Memory], 32);
	setProperty("DPTF-SsdTemp", temps[Dptf::Ssd], 32);
	setProperty("DPTF-CpuTemp", temps[Dptf::Cpu], 32);
	setProperty("DPTF-PL1Mw", limits.pl1, 32);
	setProperty("DPTF-PL2Mw", limits.pl2, 32);
	setProperty("DPTF-MSR-Limit", rdmsr64(MsrPkgPowerLimit), 64);
	if (mmioLimit) {
		auto registers = reinterpret_cast<volatile uint32_t *>(mmioLimit->getVirtualAddress());
		setProperty("DPTF-MMIO-Limit", static_cast<uint64_t>(registers[1]) << 32 | registers[0], 64);
	}

	dptfTimer->setTimeoutMS(DptfPeriodMs);
}
