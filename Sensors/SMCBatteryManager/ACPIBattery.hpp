//
//  ACPIBattery.hpp
//  SMCBatteryManager
//
//  Copyright © 2018 usrsse2. All rights reserved.
//

#ifndef ACPIBattery_hpp
#define ACPIBattery_hpp

#include <IOKit/IOService.h>
#include <IOKit/IOReportTypes.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/IOTimerEventSource.h>
#include "kern_sbat_core.h"

class ACPIBattery {
public:

	/**
	 * Battery device identifier
	 */
	static constexpr const char *PnpDeviceIdBattery = "PNP0C0A";

	/**
	 *  Quick battery info refresh in milliseconds
	 */
	static constexpr uint32_t QuickPollInterval = SBAT_QUICK_POLL_MS;

	/**
	 *  Full battery info refresh in milliseconds
	 */
	static constexpr uint32_t NormalPollInterval = SBAT_NORMAL_POLL_MS;

	/**
	 *  Reference to shared lock for refreshing battery info
	 */
	IOSimpleLock *batteryInfoLock {nullptr};

	/**
	 *  Reference to shared battery info
	 */
	BatteryInfo *batteryInfo {nullptr};

	/**
	 *  Dummy constructor
	 */
	ACPIBattery() {}

	/**
	 *  Actual constructor representing a real device with its own index and shared info struct
	 */
	ACPIBattery(IOACPIPlatformDevice *device, int32_t id, IOSimpleLock *lock, BatteryInfo *info) :
		device(device), id(id), batteryInfoLock(lock), batteryInfo(info) {}

	/**
	 *  Refresh battery static information
	 *  WARNING: updateStaticStatus and updateRealTimeStatus should run sequentially!
	 *
	 *  @param quickPoll  do a quick update
	 *
	 *  @return true when battery is fully charged
	 */
	bool updateRealTimeStatus(bool quickPoll);

	/**
	 *  Refresh battery static information
	 *  WARNING: updateStaticStatus and updateRealTimeStatus should run sequentially!
	 *
	 *  @param calculatedACAdapterConnection  optional ac adapter status if assumed
	 *
	 *  @retun true when battery is connected
	 */
	bool updateStaticStatus(bool *calculatedACAdapterConnection=nullptr);
	
	/**
	 *  Supplement info config
	 */
	int32_t supplementConfig {-1};

	/**
	 *  QuickPoll will be disable when average rate is available from EC
	 */
	bool averageRateAvailable {false};

private:
	uint32_t getNumberFromArray(OSArray *array, uint32_t index);

	void getStringFromArray(OSArray *array, uint32_t index, char *dst, uint32_t dstSize);

	/**
	 *  Obtain aggregated battery information from ACPI
	 *
	 *  @param bi        battery info to update
	 *  @param extended  read extended info
	 *
	 *  @return true on success
	 */
	bool getBatteryInfo(BatteryInfo &bi, bool extended);

	/**
	 *  Current battery id
	 */
	int32_t id {-1};

	/**
	 *  Current battery ACPI device
	 */
	IOACPIPlatformDevice *device {nullptr};

	/**
	 *  Related ACPI methods
	 */
	static constexpr const char *AcpiStatus               = "_STA";
	static constexpr const char *AcpiBatteryInformation   = "_BIF";
	static constexpr const char *AcpiBatteryInformationEx = "_BIX";
	static constexpr const char *AcpiBatteryStatus        = "_BST";
	static constexpr const char *AcpiBatteryInfoSup       = "CBIS";
	static constexpr const char *AcpiBatteryStatusSup     = "CBSS";

	/**
	 *  Battery Static Information pack layout
	 */
	enum {
		BIFPowerUnit,                    // Integer (DWORD)
		BIFDesignCapacity,               // Integer (DWORD)
		BIFLastFullChargeCapacity,       // Integer (DWORD)
		BIFBatteryTechnology,            // Integer (DWORD)
		BIFDesignVoltage,                // Integer (DWORD)
		BIFDesignCapacityOfWarning,      // Integer (DWORD)
		BIFDesignCapacityOfLow,          // Integer (DWORD)
		BIFBatteryCapacityGranularity1,  // Integer (DWORD)
		BIFBatteryCapacityGranularity2,  // Integer (DWORD)
		BIFModelNumber,                  // String (ASCIIZ)
		BIFSerialNumber,                 // String (ASCIIZ)
		BIFBatteryType,                  // String (ASCIIZ)
		BIFOEMInformation                // String (ASCIIZ)
	};

	/**
	 *  Extended Battery Static Information pack layout
	 */
	enum {
		BIXRevision,                    //Integer
		BIXPowerUnit,
		BIXDesignCapacity,
		BIXLastFullChargeCapacity,      //Integer (DWORD)
		BIXBatteryTechnology,
		BIXDesignVoltage,
		BIXDesignCapacityOfWarning,
		BIXDesignCapacityOfLow,
		BIXCycleCount,                  //Integer (DWORD)
		BIXMeasurementAccuracy,         //Integer (DWORD)
		BIXMaxSamplingTime,             //Integer (DWORD)
		BIXMinSamplingTime,             //Integer (DWORD)
		BIXMaxAveragingInterval,        //Integer (DWORD)
		BIXMinAveragingInterval,        //Integer (DWORD)
		BIXBatteryCapacityGranularity1,
		BIXBatteryCapacityGranularity2,
		BIXModelNumber,
		BIXSerialNumber,
		BIXBatteryType,
		BIXOEMInformation,
	};

};

#endif /* ACPIBattery_hpp */
