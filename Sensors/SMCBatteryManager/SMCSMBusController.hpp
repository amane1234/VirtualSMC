//
//  SMCSMBusController.hpp
//  SMCBatteryManager
//
//  Copyright © 2018 usrsse2. All rights reserved.
//

#ifndef SMCSMBusController_hpp
#define SMCSMBusController_hpp

#include <Headers/kern_util.hpp>
#include <IOKit/IOService.h>
#include <IOKit/IOSMBusController.h>
#include <IOKit/battery/AppleSmartBatteryCommands.h>
#include "BatteryManager.hpp"

class EXPORT SMCSMBusController : public IOSMBusController {
	OSDeclareDefaultStructors(SMCSMBusController)

	/**
	 *  This is here to avoid collisions in case of future expansion of IOSMBusController class.
	 *  WARNING! It is important that this is the first member of the class!
	 */
	void *reserved[8] {};

	/**
	 *  Supported power states
	 */
	IOPMPowerState smbusPowerStates[2] {
		{1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
	};

	/**
	 *  Sensible defaults for timer probing and rechecking the new commands.
	 *  Note: when it was 1000, after extending the code it failed to read all data in 10 seconds,
	 *  so AppleSmartBatteryManager aborted polling.
	 */
	static constexpr uint32_t TimerTimeoutMs = 100;

	/**
	 *  Delay before completing a queued request. The timer only runs while requests are queued, so
	 *  this is shorter than the old periodic TimerTimeoutMs; a full AppleSmartBatteryManager update
	 *  issues dozens of requests one after another.
	 */
	static constexpr uint32_t RequestCompletionDelayMs = 10;

	/**
	 *  The completion timer is pending. Only accessed on the controller work loop.
	 */
	bool timerArmed {false};

	/**
	 *  A workloop in charge of handling timer events with requests.
	 */
	IOWorkLoop *workLoop {nullptr};

	/**
	 *  Timer event source for processing requests.
	 */
	IOTimerEventSource *timer {nullptr};

	/**
	 *  Registered SMBus requests.
	 */
	OSArray *requestQueue {nullptr};

public:
	/**
	 *  Perform initialisation.
	 *
	 *  @param properties  matching properties.
	 *
	 *  @return true on success.
	 */
	bool init(OSDictionary *properties) override;

	/**
	 *  Decide on target compatibility.
	 *
	 *  @param provider  parent IOService object
	 *  @param score     probing score
	 *
	 *  @return self if we could load anyhow.
	 */
	IOService *probe(IOService *provider, SInt32 *score) override;
	
	/**
	 *  Start the driver by setting up the workloop and preparing the matching.
	 *
	 *  @param provider  parent IOService object
	 *
	 *  @return true on success
	 */
	bool start(IOService *provider) override;
	
	/**
	 *  Dummy unload of the driver (currently no-op!).
	 *
	 *  @param provider  parent IOService object
	 */
	void stop(IOService *provider) override;

	/**
	 *  Handle external notification from ACPI battery instance
	 *
	 *  @param target  SMCSMBusController instance
	 *
	 *  @return kIOReturnSuccess
	 */
	static IOReturn handleACPINotification(void *target);
	
	/**
	 *  Handle notification about going to sleep or waking up
	 *
	 *  @param state   Power state (0 - sleep, 1 - wake)
	 *  @param device  SMCBatteryManager
	 *  @return kIOPMAckImplied
	 */
	IOReturn setPowerState(unsigned long state, IOService * device) override;
	
protected:
	/**
	 *  Returns the current work loop.
	 *  We should properly override this, as our provider has no work loop.
	 *
	 *  @return current workloop for request handling.
	 */
	IOWorkLoop *getWorkLoop() const override {
		return workLoop;
	}

	/**
	 *  Request handling routine used for handling battery commands.
	 *
	 *  @param request request to handle
	 *
	 *  @return request handling result.
	 */
	IOSMBusStatus startRequest(IOSMBusRequest *request) override;

	/**
	 *  Timer event used to handled queued AppleSmartBatteryManager SMBus requests.
	 */
	void handleBatteryCommandsEvent();
	
	/**
	 *  Holds value of batteriesConnected() when the previous notification was sent, must be guarded by stateLock
	 *
	 *  @return true on success
	 */
	bool prevBatteriesConnected {false};

	/**
	 *  Holds value of adaptersConnected() when the previous notification was sent, must be guarded by stateLock
	 *
	 *  @return true on success
	 */
	bool prevAdaptersConnected {false};
};

#endif /* SMCSMBusController_hpp */
