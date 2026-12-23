// Host test of AdapterTrust, the _PSR check after wake. make -C Tests test_battery
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "../Sensors/SMCBatteryManager/BatteryManagerState.hpp"

int main() {
	AdapterTrust t;
	// Not after a wake: a weak adapter discharging the battery stays connected
	assert(!t.ignore(true));

	// Stale _PSR=1 after wake while discharging
	t.suspect = true;
	assert(t.ignore(true));
	t.update(true, true, false);
	assert(t.ignore(true));
	t.update(true, true, true);
	assert(t.ignore(true));

	// _BST briefly not discharging during quick polling must not end the distrust
	t.update(true, false, false);
	assert(t.ignore(true));

	// Charger plugged in: connected at once, trusted again once settled
	assert(!t.ignore(false));
	t.update(true, false, true);
	assert(!t.ignore(true));

	// Firmware that reports the unplug correctly ends the distrust as well
	t.suspect = true;
	t.update(false, true, true);
	assert(!t.suspect);

	puts("battery trust: ok");
	return 0;
}
