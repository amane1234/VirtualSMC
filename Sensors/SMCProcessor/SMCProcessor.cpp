//
//  sens_cpu.cpp
//  SensorsCPU
//
//  Based on code by mercurysquad, superhai © 2008
//  Based on code from Open Hardware Monitor project by Michael Möller © 2011
//  Based on code by slice © 2013
//  Portions copyright © 2010 Natan Zalkin <natan.zalkin@me.com>.
//  Copyright © 2018 vit9696. All rights reserved.
//

#include <VirtualSMCSDK/kern_vsmcapi.hpp>
#include <Headers/kern_time.hpp>
#include <Headers/kern_devinfo.hpp>
#include <Headers/kern_version.hpp>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOTimerEventSource.h>

extern "C" {
#include <i386/pmCPU.h>
}


#include "SMCProcessor.hpp"
#include "KeyImplementations.hpp"

OSDefineMetaClassAndStructors(SMCProcessor, IOService)

bool ADDPR(debugEnabled) = false;
uint32_t ADDPR(debugPrintDelay) = 0;

void SMCProcessor::readTjmax() {
	uint32_t cpu = cpu_number();
	if (cpu < CPUInfo::MaxCpus && cpuTopology.numberToLogical[cpu] == 0) {
		uint64_t tjmax;
		if (readMsr(MSR_TEMPERATURE_TARGET, tjmax)) {
			counters.tjmax[cpuTopology.numberToPackage[cpu]] =
				static_cast<uint8_t>(getBitField<uint64_t>(tjmax, 23, 16));
		} else {
			// All Nehalem+ processors support MSR_TEMPERATURE_TARGET, but let's have a failsafe value.
			counters.tjmax[cpuTopology.numberToPackage[cpu]] = 100;
		}
	}
}

void SMCProcessor::readRapl() {
	uint32_t cpu = cpu_number();
	if (cpu < CPUInfo::MaxCpus && cpuTopology.numberToLogical[cpu] == 0) {
		auto pkg = cpuTopology.numberToPackage[cpu];
		uint64_t msr;
		if (readMsr(MSR_RAPL_POWER_UNIT, msr)) {
			// auto powerUnits = static_cast<uint8_t>(getBitField<uint64_t>(msr, 3, 0));
			auto energyUnits = static_cast<uint8_t>(getBitField<uint64_t>(msr, 12, 8));
			// auto timeUnits = static_cast<uint8_t>(getBitField<uint64_t>(msr, 19, 16));

			if (energyUnits > 0) {
				// e.g. 0xA0E03 -> 0.00025
				counters.energyUnits[pkg] = 1.0 / getBit<uint32_t>(energyUnits);
			}
		}

	}
}

bool SMCProcessor::bindCurrentThreadToCpu(uint32_t cpu)
{
	// Obtain power management callbacks
	pmCallBacks_t callbacks {};
	pmKextRegister(PM_DISPATCH_VERSION, nullptr, &callbacks);
	
	if (!callbacks.LCPUtoProcessor) {
		SYSLOG("scpu", "failed to obtain LCPUtoProcessor");
		return false;
	}
	
	if (!callbacks.ThreadBind) {
		SYSLOG("scpu", "failed to obtain ThreadBind");
		return false;
	}
	
	auto preemptionLock = IOSimpleLockAlloc();
	if (!preemptionLock) {
		SYSLOG("scpu", "Preemption lock cannot be allocated");
		return false;
	}
	
	IOSimpleLockLock(preemptionLock);
	
	bool success = true;
	auto enable = ml_set_interrupts_enabled(FALSE);
	auto processor = callbacks.LCPUtoProcessor(cpu);
	if (processor != nullptr) {
		callbacks.ThreadBind(processor);
	} else {
		SYSLOG("scpu", "failed to call LCPUtoProcessor with cpu %u", cpu);
		success = false;
	}

	IOSimpleLockUnlock(preemptionLock);
	ml_set_interrupts_enabled(enable);
	
	IOSimpleLockFree(preemptionLock);

	return success;
}

void SMCProcessor::staticThreadEntry(thread_call_param_t param0, thread_call_param_t param1)
{
	auto *that = OSDynamicCast(SMCProcessor, reinterpret_cast<OSObject*>(param0));
	if (!that) {
		SYSLOG("scpu", "Failed to get pointer to SMIMonitor");
		return;
	}
	
	uint32_t cpu = static_cast<uint32_t>(reinterpret_cast<uint64_t>(param1));
	// This should not happen
	if (cpu >= CPUInfo::MaxCpus) {
		SYSLOG("scpu", "CPU number cannot exceed %zu", CPUInfo::MaxCpus);
		return;
	}
	
	DBGLOG("scpu", "staticThreadEntry for CPU number %u is started", cpu);

	if (!that->bindCurrentThreadToCpu(cpu))
		return;
#ifdef DEBUG
	auto enable = ml_set_interrupts_enabled(FALSE);
	assert(cpu_number() == cpu);
	ml_set_interrupts_enabled(enable);
#endif
	
	// updateCounters() ignores hyper-threaded siblings, so their threads only woke their CPU every
	// TimerTimeoutMs for nothing. Let them end right away (the first physicalCount logical CPUs of a
	// package are the physical cores, see CPUInfo::CpuTopology).
	auto package = that->cpuTopology.numberToPackage[cpu];
	if (that->cpuTopology.numberToLogical[cpu] >= that->cpuTopology.physicalCount[package]) {
		DBGLOG("scpu", "CPU %u is a hyper-threaded sibling, no worker needed", cpu);
		return;
	}

	// Each physical core used to wake every TimerTimeoutMs forever, even when nothing read the CPU
	// sensors. Park the worker while the keys are not read and resume on the next read.
	// Starting out is the same as resuming: without a reading the temperature keys report tjmax.
	bool resumed = true;
	while (!atomic_load_explicit(&that->stopWorkers, memory_order_relaxed)) {
		if (that->workersIdle()) {
			that->parkWorker();
			resumed = true;
			continue;
		}

		if (resumed) {
			// Read at once so the first values after a pause are fresh, then restart the energy
			// baselines from those readings: a 32-bit RAPL counter can wrap during a long pause.
			resumed = false;
			that->updateCounters(cpu);
			that->resetEnergyBaseline(cpu);
			continue;
		}

		IOSleep(TimerTimeoutMs);
		that->updateCounters(cpu);
	}
}

void SMCProcessor::parkWorker() {
	// Assert the wait first and check the condition afterwards. A key read that lands in between
	// still finds this thread waiting and wakes it, so no wakeup is lost; quickReschedule() never
	// needs a lock (key reads may run where a mutex is not allowed).
	uint64_t deadline;
	clock_interval_to_deadline(WorkerIdleWaitMs, kMillisecondScale, &deadline);
	assert_wait_deadline(workerEvent(), THREAD_UNINT, deadline);
	if (!workersIdle() || atomic_load_explicit(&stopWorkers, memory_order_relaxed)) {
		// Cancel our own wait: thread_block() then returns at once. Other parked workers wake too
		// and simply re-check.
		wakeWorkers();
	}
	thread_block(THREAD_CONTINUE_NULL);
}

void SMCProcessor::resetEnergyBaseline(uint32_t cpu) {
	if (cpu >= CPUInfo::MaxCpus || cpuTopology.numberToLogical[cpu] != 0)
		return;
	auto package = cpuTopology.numberToPackage[cpu];
	// Under counterLock so timerCallback never sees a half-reset baseline, and with the time of the
	// reading so the next power value covers only the time since it.
	IOSimpleLockLock(counterLock);
	for (size_t i = 0; i < Counters::EnergyTotal; i++)
		counters.energyBefore[package][i] = counters.energyAfter[package][i];
	counters.energyTimeBefore[package] = counters.energyTimeAfter[package];
	IOSimpleLockUnlock(counterLock);
}

void SMCProcessor::updateCounters(uint32_t cpu) {
	// This should not happen
	if (cpu >= CPUInfo::MaxCpus)
		return;

	// Ignore hyper-threaded cores
	auto package = cpuTopology.numberToPackage[cpu];
	auto logical = cpuTopology.numberToLogical[cpu];
	if (logical >= cpuTopology.physicalCount[package])
		return;

	uint64_t msr = 0;

	// Temperature per core
	if (counters.eventFlags & Counters::ThermalCore) {
		auto physical = cpuTopology.numberToPhysicalUnique(cpu);
		if ((msr = rdmsr64(MSR_IA32_THERM_STATUS)) & 0x80000000) {
			counters.thermalStatus[physical] =
				getBitField<uint32_t>(static_cast<uint32_t>(msr), 22, 16);
		}
	}

	if (logical == 0) {
		// Temperature per package
		if ((counters.eventFlags & Counters::ThermalPackage) &&
			((msr = rdmsr64(MSR_IA32_PACKAGE_THERM_STATUS)) & 0x80000000)) {
			counters.thermalStatusPackage[package] =
				getBitField<uint32_t>(static_cast<uint32_t>(msr), 22, 16);
		}

		// Energy counters, stored together with the time they were read at (see timerCallback)
		if (counters.eventFlags & Counters::PowerAny) {
			uint64_t energy[Counters::EnergyTotal] {};
			for (size_t i = 0; i < Counters::EnergyTotal; i++) {
				if (counters.eventFlags & Counters::energyFlags(i))
					energy[i] = rdmsr64(Counters::energyMsrs(i));
			}
			auto time = getCurrentTimeNs();

			IOSimpleLockLock(counterLock);
			for (size_t i = 0; i < Counters::EnergyTotal; i++) {
				counters.energyAfter[package][i] = energy[i];
				if (counters.energyTimeBefore[package] == 0)
					counters.energyBefore[package][i] = energy[i];
			}
			counters.energyTimeAfter[package] = time;
			if (counters.energyTimeBefore[package] == 0)
				counters.energyTimeBefore[package] = time;
			IOSimpleLockUnlock(counterLock);
		}

		// Voltage support
		if (counters.eventFlags & Counters::Voltage) {
			counters.voltage[package] = getBitField<uint64_t>(rdmsr64(MSR_PERF_STATUS), 47, 32) /
				static_cast<float>(getBit(13));
		}
	}
}

void SMCProcessor::timerCallback() {
	IOSimpleLockLock(counterLock);
	if (counters.eventFlags) {
		auto time = getCurrentTimeNs();
		auto timerDelta = time - timerEventLastTime;

		timerEventLastTime = time;

		// Recalculate real energy values after time. The workers read the counters on their own schedule, so
		// the energy must be divided by the time between their readings and not between the timer triggers:
		// a trigger may see no new reading or two of them, which showed up as zero or doubled power.
		if (counters.eventFlags & Counters::PowerAny) {
			for (size_t i = 0; i < cpuTopology.packageCount; i++) {
				auto energyDelta = counters.energyTimeAfter[i] - counters.energyTimeBefore[i];
				if (energyDelta < MinDeltaForRescheduleNs)
					continue;
				counters.energyTimeBefore[i] = counters.energyTimeAfter[i];
				for (size_t j = 0; j < Counters::EnergyTotal; j++) {
					// RAPL energy status counters are 32 bits wide (bits 63:32 are reserved). Wrapping around
					// UINT64_MAX turned every counter overflow (every few hours) into an absurd power spike;
					// 32-bit unsigned subtraction handles the wrap.
					double p = static_cast<uint32_t>(static_cast<uint32_t>(counters.energyAfter[i][j]) -
													 static_cast<uint32_t>(counters.energyBefore[i][j]));

					counters.energyBefore[i][j] = counters.energyAfter[i][j];
					counters.power[i][j] = p / (energyDelta / 1000000000.0) * counters.energyUnits[i];
				}
			}
		}

		// timerEventSource->setTimeoutMS calls thread_call_enter_delayed_with_leeway, which spins.
		// If the previous one was too long ago, schedule another one for differential recalculation!
		if (timerDelta > MaxDeltaForRescheduleNs)
			timerEventScheduled = timerEventSource->setTimeoutMS(TimerTimeoutMs) == kIOReturnSuccess;
		else
			timerEventScheduled = false;
	}

	IOSimpleLockUnlock(counterLock);
}

void SMCProcessor::setupKeys(size_t coreOffset) {
	uint32_t val = 0;
	
	// MSR_IA32_THERM_STATUS Digital Readout (RO) supported If CPUID.06H:EAX[0] = 1
	if (CPUInfo::getCpuid(6, 0, &val) && (val & getBit<uint32_t>(0)))
		counters.eventFlags |= Counters::ThermalCore;

	// MSR_IA32_PACKAGE_THERM_STATUS supported If CPUID.06H: EAX[6] = 1
	// Bit 06: PTM. Package thermal management is supported if set.
	if (CPUInfo::getCpuid(6, 0, &val) && (val & getBit<uint32_t>(6)))
		counters.eventFlags |= Counters::ThermalPackage;

	// Great Intel has no way to determine whether RAPL is available, so all the projects
	// hardcode it based on cpu identification. Assume it will not be removed in the future.
	if (cpuGeneration >= CPUInfo::CpuGeneration::SandyBridge) {
		mp_rendezvous_no_intrs([](void *cpu) {
			static_cast<SMCProcessor *>(cpu)->readRapl();
		}, this);

		if (counters.energyUnits[0] > 0) {
			// Linux kernel checks the availability of RAPL msrs by reading them and comparing to zero.
			// Assume they are available on any core and cpu package if at all.
			uint64_t msr;
			if (readMsr(MSR_PKG_ENERGY_STATUS, msr))
				counters.eventFlags |= Counters::PowerTotal;
			if (readMsr(MSR_PP0_ENERGY_STATUS, msr))
				counters.eventFlags |= Counters::PowerCores;
			if (readMsr(MSR_PP1_ENERGY_STATUS, msr))
				counters.eventFlags |= Counters::PowerUncore;
			if (readMsr(MSR_DRAM_ENERGY_STATUS, msr))
				counters.eventFlags |= Counters::PowerDram;
		}

		// Also called MSR_IA32_PERF_STS, but the format we rely on refers to MSR_PERF_STATUS.
		uint64_t msr;
		if (readMsr(MSR_PERF_STATUS, msr))
			counters.eventFlags |= Counters::Voltage;
	}

	DBGLOG("scpu", "resulting event flags: %u, total cores: %u, total pkg: %u", counters.eventFlags, cpuTopology.totalPhysical(), cpuTopology.packageCount);

	// The following key additions are to be sorted!
	uint8_t core = 0, pkg = 0, coreInPkg = 0;
	// Key indexes start at coreOffset, do not run past the last one
	uint8_t maxCores = min(cpuTopology.totalPhysical(), MaxIndexCount - coreOffset);

	if (counters.eventFlags & Counters::PowerCores) {
		VirtualSMCAPI::addKey(KeyPC0C, vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp96, new CpEnergyKey(this, Counters::EnergyCoresIdx)));
		VirtualSMCAPI::addKey(KeyPC0R, vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp96, new CpEnergyKey(this, Counters::EnergyCoresIdx)));
		VirtualSMCAPI::addKey(KeyPCAM, vsmcPlugin.data, VirtualSMCAPI::valueWithFlt(0, new CpEnergyKey(this, Counters::EnergyCoresIdx)));
		VirtualSMCAPI::addKey(KeyPCPC, vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp96, new CpEnergyKey(this, Counters::EnergyCoresIdx)));
	}

	if (counters.eventFlags & Counters::PowerUncore) {
		VirtualSMCAPI::addKey(KeyPC0G, vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp96, new CpEnergyKey(this, Counters::EnergyUncoreIdx)));
		VirtualSMCAPI::addKey(KeyPCGC, vsmcPlugin.data, VirtualSMCAPI::valueWithFlt(0, new CpEnergyKey(this, Counters::EnergyUncoreIdx)));
		VirtualSMCAPI::addKey(KeyPCGM, vsmcPlugin.data, VirtualSMCAPI::valueWithFlt(0, new CpEnergyKey(this, Counters::EnergyUncoreIdx)));
		VirtualSMCAPI::addKey(KeyPCPG, vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp96, new CpEnergyKey(this, Counters::EnergyUncoreIdx)));
	}

	if (counters.eventFlags & Counters::PowerDram) {
		VirtualSMCAPI::addKey(KeyPC3C, vsmcPlugin.data, VirtualSMCAPI::valueWithFlt(0, new CpEnergyKey(this, Counters::EnergyDramIdx)));
		VirtualSMCAPI::addKey(KeyPCEC, vsmcPlugin.data, VirtualSMCAPI::valueWithFlt(0, new CpEnergyKey(this, Counters::EnergyDramIdx)));
	}

	if (counters.eventFlags & Counters::PowerTotal) {
		VirtualSMCAPI::addKey(KeyPCPR, vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp96, new CpEnergyKey(this, Counters::EnergyTotalIdx)));
		VirtualSMCAPI::addKey(KeyPCPT, vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp96, new CpEnergyKey(this, Counters::EnergyTotalIdx)));
		VirtualSMCAPI::addKey(KeyPCTR, vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp96, new CpEnergyKey(this, Counters::EnergyTotalIdx)));
	}

	//TODO: we report exact same temperature to all keys (raw and filtered) and do zero error correction.
	// We also are unaware of fractional part of the temperature reported like in Intel Power Gadget.
	while (core < maxCores) {
		// Unlike real Macs our keys are not writable!
		if (counters.eventFlags & Counters::ThermalCore) {
			VirtualSMCAPI::addKey(KeyTC0C(coreOffset + core), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TempCore(this, pkg, core)));
			VirtualSMCAPI::addKey(KeyTC0c(coreOffset + core), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TempCore(this, pkg, core)));
		}

		core++;
		coreInPkg++;
		if (coreInPkg >= cpuTopology.physicalCount[pkg]) {
			coreInPkg = 0;
			pkg++;
		}
	}
	
	for (pkg = 0; pkg < cpuTopology.packageCount; pkg++) {
		if (counters.eventFlags & Counters::ThermalPackage) {
			VirtualSMCAPI::addKey(KeyTC0D(pkg), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TempPackage(this, pkg)));
			VirtualSMCAPI::addKey(KeyTC0E(pkg), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TempPackage(this, pkg)));
			VirtualSMCAPI::addKey(KeyTC0F(pkg), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TempPackage(this, pkg)));
			VirtualSMCAPI::addKey(KeyTC0G(pkg), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78));
			VirtualSMCAPI::addKey(KeyTC0H(pkg), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TempPackage(this, pkg)));
			VirtualSMCAPI::addKey(KeyTC0J(pkg), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78));
			VirtualSMCAPI::addKey(KeyTC0P(pkg), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TempPackage(this, pkg)));
			VirtualSMCAPI::addKey(KeyTC0p(pkg), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp78, new TempPackage(this, pkg)));
		}

		if (counters.eventFlags & Counters::Voltage)
			VirtualSMCAPI::addKey(KeyVC0C(pkg), vsmcPlugin.data, VirtualSMCAPI::valueWithSp(0, SmcKeyTypeSp3c, new VoltagePackage(this, pkg)));
	}
	qsort(const_cast<VirtualSMCKeyValue *>(vsmcPlugin.data.data()), vsmcPlugin.data.size(), sizeof(VirtualSMCKeyValue), VirtualSMCKeyValue::compare);
}

IOService *SMCProcessor::probe(IOService *provider, SInt32 *score) {
	if (getKernelVersion() < KernelVersion::Lion) {
		DBGLOG("scpu", "unsupported before 10.7");
		return nullptr;
	}

	return IOService::probe(provider, score);
}

size_t SMCProcessor::getCoreOffset() {
	// Some laptop models start core sensors not with 0, but actually with 1.
	size_t coreOffset = 0;
	auto model = BaseDeviceInfo::get().modelIdentifier;
	auto isdigit = [](auto l) { return l >= '0' && l <= '9'; };
	if (!strncmp(model, "MacBook", strlen("MacBook"))) {
		auto rmodel = model + strlen("MacBook");

		if (!strncmp(rmodel, "Air", strlen("Air"))) {
			// MacBookAir6,1 and above
			const char *suffix = rmodel + strlen("Air");
			if (isdigit(suffix[0]) && (isdigit(suffix[1]) || suffix[0] >= '6'))
				coreOffset = 1;
		} else if (!strncmp(rmodel, "Pro", strlen("Pro"))) {
			const char *suffix = rmodel + strlen("Pro");
			if (isdigit(suffix[0]) && isdigit(suffix[1]) && ((suffix[0] == '1' && suffix[1] >= '3') || suffix[0] > '1')) {
				// MacBookPro13,1 and above
				coreOffset = 1;
			} else {
				// Select MacBookPro models of previous generations (excluding: 10,2; 11,1; 12,x)
				const char *matches[] { "8,", "9,", "10,1", "11,2", "11,3", "11,4", "11,5" };
				for (auto &match : matches) {
					if (!strncmp(suffix, match, strlen(match))) {
						coreOffset = 1;
						break;
					}
				}
			}
		} else if (isdigit(rmodel[0]) && (isdigit(rmodel[1]) || rmodel[0] >= '8')) {
			// MacBook8,1 and above
			coreOffset = 1;
		}
	} else if (!strncmp(model, "Macmini", strlen("Macmini"))) {
		// Macmini8,1 and above
		const char *suffix = model + strlen("Macmini");
		if (isdigit(suffix[0]) && suffix[0] >= '8')
			coreOffset = 1;
	}

	return coreOffset;
}

bool SMCProcessor::start(IOService *provider) {
	DBGLOG("scpu", "starting up cpu sensors");

	if (!IOService::start(provider)) {
		SYSLOG("scpu", "failed to start the parent");
		return false;
	}

	setProperty("VersionInfo", kextVersion);

	auto &bdi = BaseDeviceInfo::get();
	cpuGeneration = bdi.cpuGeneration;
	cpuFamily = bdi.cpuFamily;
	cpuModel = bdi.cpuModel;
	cpuStepping = bdi.cpuStepping;
	if (cpuGeneration == CPUInfo::CpuGeneration::Unknown ||
		cpuGeneration < CPUInfo::CpuGeneration::Penryn) {
		SYSLOG("scpu", "failed to find a compatible processor");
		return false;
	}

	DBGLOG("scpu", "obtained generation %d %X:%X:%X", cpuGeneration, cpuFamily, cpuModel, cpuStepping);

	atomic_init(&stopWorkers, false);
	// Let the workers run for the first WorkerIdleNs so early reads see current values
	atomic_init(&lastKeyReadNs, getCurrentTimeNs());

	// Prepare time sources and event loops
	bool success = true;
	counterLock = IOSimpleLockAlloc();
	workloop = IOWorkLoop::workLoop();
	timerEventSource = IOTimerEventSource::timerEventSource(this, [](OSObject *object, IOTimerEventSource *sender) {
		auto cp = OSDynamicCast(SMCProcessor, object);
		if (cp) cp->timerCallback();
	});
	if (!timerEventSource || !workloop || !counterLock) {
		SYSLOG("scpu", "failed to create workloop, timer event source, or counter lock");
		success = false;
	}

	if (success && workloop->addEventSource(timerEventSource) != kIOReturnSuccess) {
		SYSLOG("scpu", "failed to add timer event source");
		success = false;
	}

	if (success && !CPUInfo::getCpuTopology(cpuTopology)) {
		SYSLOG("scpu", "failed to get cpu topology");
		success = false;
	}

	if (success) {
		mp_rendezvous_no_intrs([](void *cpu) {
			static_cast<SMCProcessor *>(cpu)->readTjmax();
		}, this);

		// Cannot find this bit in Intel Software Developer manual
		uint8_t fallbackTjmax = (cpuGeneration == CPUInfo::CpuGeneration::Penryn &&
			(rdmsr64(MSR_IA32_PLATFORM_ID) & 0x10000000)) ? 105 : 100;

		// Check every package individually — a package other than 0 failing to read
		// MSR_TEMPERATURE_TARGET must not be left at tjmax 0 (which would make later
		// temperature - tjmax computations underflow to garbage).
		for (uint8_t i = 0; i < cpuTopology.packageCount; i++) {
			if (counters.tjmax[i] == 0) {
				SYSLOG("scpu", "tjmax temperature for package %u is 0, fallback to predefined", i);
				counters.tjmax[i] = fallbackTjmax;
			}
		}
	}

	DBGLOG("scpu", "read tjmax is %d", counters.tjmax[0]);
	
	// The workers only read what setupKeys enables, so it has to come first
	if (success)
		setupKeys(getCoreOffset());

	if (success) {
		for (uint32_t cpu=0; cpu < cpuTopology.totalLogical(); ++cpu) {
			threadHandles[cpu] = thread_call_allocate(staticThreadEntry, this);
			if (threadHandles[cpu])
				thread_call_enter1(threadHandles[cpu], reinterpret_cast<thread_call_param_t>(cpu));
			else {
				SYSLOG("scpu", "Thread for cpu %u cannot be created", cpu);
				success = false;
				break;
			}
		}
	}
	
	if (!success) {
		// Worker threads already dispatched above (staticThreadEntry) loop forever on
		// their own kernel thread until told to stop. Signal them before trying to free
		// their thread_call handles below, otherwise thread_call_free() can never
		// succeed (the call is permanently "active") and the loop underneath spins
		// forever while the orphaned workers keep dereferencing this freed instance.
		atomic_store_explicit(&stopWorkers, true, memory_order_relaxed);
		wakeWorkers();

		for (uint32_t cpu=0; cpu < cpuTopology.totalLogical(); ++cpu) {
			while (threadHandles[cpu] && !thread_call_free(threadHandles[cpu]))
				thread_call_cancel(threadHandles[cpu]);
			threadHandles[cpu] = nullptr;
		}
		// Free the lock only after the workers are gone: a resuming worker takes it.
		if (counterLock) {
			IOSimpleLockFree(counterLock);
			counterLock = nullptr;
		}
		OSSafeReleaseNULL(workloop);
		OSSafeReleaseNULL(timerEventSource);
		return false;
	}

	timerEventSource->setTimeoutMS(TimerTimeoutMs * 2);

	vsmcNotifier = VirtualSMCAPI::registerHandler(vsmcNotificationHandler, this);

	DBGLOG("scpu", "starting up cpu sensors done %d", vsmcNotifier != nullptr);

	return vsmcNotifier != nullptr;
}

void SMCProcessor::quickReschedule() {
	// A key read resumes parked workers
	auto now = getCurrentTimeNs();
	auto previous = atomic_exchange_explicit(&lastKeyReadNs, now, memory_order_relaxed);
	if (now - previous > WorkerIdleNs)
		wakeWorkers();

	if (!timerEventScheduled) {
		// Make it 10 times faster
		timerEventScheduled = timerEventSource->setTimeoutMS(TimerTimeoutMs/10) == kIOReturnSuccess;
	}
}

bool SMCProcessor::vsmcNotificationHandler(void *sensors, void *refCon, IOService *vsmc, IONotifier *notifier) {
	if (sensors && vsmc) {
		DBGLOG("scpu", "got vsmc notification");
		auto &plugin = static_cast<SMCProcessor *>(sensors)->vsmcPlugin;
		auto ret = vsmc->callPlatformFunction(VirtualSMCAPI::SubmitPlugin, true, sensors, &plugin, nullptr, nullptr);
		if (ret == kIOReturnSuccess) {
			DBGLOG("scpu", "submitted plugin");
			return true;
		} else if (ret != kIOReturnUnsupported) {
			SYSLOG("scpu", "plugin submission failure %X", ret);
		} else {
			DBGLOG("scpu", "plugin submission to non vsmc");
		}
	} else {
		SYSLOG("scpu", "got null vsmc notification");
	}
	return false;
}

void SMCProcessor::stop(IOService *provider) {
	SYSLOG("scpu", "called stop!!!");
}

EXPORT extern "C" kern_return_t ADDPR(kern_start)(kmod_info_t *, void *) {
	// Report success but actually do not start and let I/O Kit unload us.
	// This works better and increases boot speed in some cases.
	lilu_get_boot_args("liludelay", &ADDPR(debugPrintDelay), sizeof(ADDPR(debugPrintDelay)));
	ADDPR(debugEnabled) = checkKernelArgument("-vsmcdbg") || checkKernelArgument("-scpudbg") || checkKernelArgument("-liludbgall");
	return KERN_SUCCESS;
}

EXPORT extern "C" kern_return_t ADDPR(kern_stop)(kmod_info_t *, void *) {
	// It is not safe to unload VirtualSMC plugins!
	return KERN_FAILURE;
}
