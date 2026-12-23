//
//  KeyImplementations.cpp
//  SMCBatteryManager
//
//  Copyright © 2018 usrsse2. All rights reserved.
//

#include "KeyImplementations.hpp"
#include "SMCBatteryManager.hpp"

// The values are made by kern_sbat_core
static SMC_RESULT readKey(uint32_t key, size_t index, SMC_DATA *data) {
	auto &bmgr = *BatteryManager::getShared();
	IOSimpleLockLock(bmgr.stateLock);
	sbat_read_key(&bmgr.state, bmgr.batteriesCount, bmgr.adapterCount, key, static_cast<uint32_t>(index), data);
	IOSimpleLockUnlock(bmgr.stateLock);
	return SmcSuccess;
}

SMC_RESULT ACID::readAccess() { return readKey(SBAT_KEY_ACID, 0, data); }
SMC_RESULT ACIN::readAccess() { return readKey(SBAT_KEY_ACIN, 0, data); }
SMC_RESULT AC_N::readAccess() { return readKey(SBAT_KEY_AC_N, 0, data); }
SMC_RESULT B0AC::readAccess() { return readKey(SBAT_KEY_B0AC, index, data); }
SMC_RESULT B0AV::readAccess() { return readKey(SBAT_KEY_B0AV, index, data); }
SMC_RESULT B0BI::readAccess() { return readKey(SBAT_KEY_B0BI, index, data); }
SMC_RESULT B0CT::readAccess() { return readKey(SBAT_KEY_B0CT, index, data); }
SMC_RESULT B0FC::readAccess() { return readKey(SBAT_KEY_B0FC, index, data); }
SMC_RESULT B0PS::readAccess() { return readKey(SBAT_KEY_B0PS, index, data); }
SMC_RESULT B0RM::readAccess() { return readKey(SBAT_KEY_B0RM, index, data); }
SMC_RESULT B0St::readAccess() { return readKey(SBAT_KEY_B0St, index, data); }
SMC_RESULT B0TF::readAccess() { return readKey(SBAT_KEY_B0TF, index, data); }
SMC_RESULT BATP::readAccess() { return readKey(SBAT_KEY_BATP, 0, data); }
SMC_RESULT BBAD::readAccess() { return readKey(SBAT_KEY_BBAD, 0, data); }
SMC_RESULT BBIN::readAccess() { return readKey(SBAT_KEY_BBIN, 0, data); }
SMC_RESULT BFCL::readAccess() { return readKey(SBAT_KEY_BFCL, 0, data); }
SMC_RESULT BNum::readAccess() { return readKey(SBAT_KEY_BNum, 0, data); }
SMC_RESULT BSIn::readAccess() { return readKey(SBAT_KEY_BSIn, 0, data); }
SMC_RESULT BRSC::readAccess() { return readKey(SBAT_KEY_BRSC, 0, data); }
SMC_RESULT CHBI::readAccess() { return readKey(SBAT_KEY_CHBI, 0, data); }
SMC_RESULT CHBV::readAccess() { return readKey(SBAT_KEY_CHBV, 0, data); }
SMC_RESULT CHLC::readAccess() { return readKey(SBAT_KEY_CHLC, 0, data); }

SMC_RESULT TB0T::readAccess() {
	uint16_t *ptr = reinterpret_cast<uint16_t *>(data);
	IOSimpleLockLock(BatteryManager::getShared()->stateLock);
	*ptr = VirtualSMCAPI::encodeSp(SmcKeyTypeSp78, BatteryManager::getShared()->state.btInfo[index].state.temperature);
	IOSimpleLockUnlock(BatteryManager::getShared()->stateLock);
	return SmcSuccess;
}
