//
//  kern_pmio.cpp
//  VirtualSMC
//
//  Copyright © 2017 vit9696. All rights reserved.
//

#include <Headers/kern_util.hpp>

#include "kern_vsmc.hpp"
#include "kern_pmio.hpp"

const SMCInfo::Memory SMCProtocolPMIO::MemoryInfo[] {
	{0, SMCProtocolPMIO::WindowAllocSize, VM_PROT_READ}
};

const size_t SMCProtocolPMIO::MemoryInfoSize {arrsize(MemoryInfo)};

#if defined(VSMC_RUST)
// VirtualSMCCoreRust has these values built in; they must match AppleSmc.h
static_assert(VSMC_PMIO_MAX_DATA == SMC_MAX_DATA_SIZE && sizeof(vsmc_pmio) == 136, "kern_vsmc_core.h layout");
static_assert(SMC_STATUS_AWAITING_DATA == 0x01 && SMC_STATUS_BUSY == 0x04 && SMC_STATUS_GOT_COMMAND == 0x08 &&
			  SMC_STATUS_KEY_DONE == 0x20 && SMC_STATUS_READY == 0x40, "status bits (pmio.rs)");
static_assert(SmcCmdReadValue == 0x10 && SmcCmdWriteValue == 0x11 && SmcCmdGetKeyFromIndex == 0x12 &&
			  SmcCmdGetKeyInfo == 0x13 && SmcCmdReset == 0x14, "commands (pmio.rs)");
static_assert(SmcSuccess == 0 && SmcCommCollision == 128 && SmcSpuriousData == 129 && SmcBadCommand == 130 &&
			  SmcKeySizeMismatch == 135, "results (pmio.rs)");
static_assert(sizeof(SMC_KEY) == 4 && sizeof(SMC_KEY_INDEX) == 4 && sizeof(SMC_KEY_TYPE) == 4 &&
			  sizeof(SMC_DATA_SIZE) == 1 && sizeof(SMC_KEY_ATTRIBUTES) == 1, "field sizes (pmio.rs)");
#endif

#if defined(VSMC_RUST)

void SMCProtocolPMIO::handleRequest(uint32_t request) {
	auto keystore = VirtualSMC::getKeystore();
	switch (request) {
		case VSMC_PMIO_REQ_READ_VALUE: {
			const VirtualSMCValue *value {nullptr};
			auto result = keystore->readValueByName(state.key, value);
			SMC_DATA_SIZE size {0};
			const SMC_DATA *src = (result == SmcSuccess && value) ? value->get(size) : nullptr;
			vsmc_pmio_complete_read(&state, result, src, src ? size : 0);
			break;
		}
		case VSMC_PMIO_REQ_WRITE_VALUE:
			vsmc_pmio_complete_write(&state, keystore->writeValueByName(state.key, state.buffer));
			break;
		case VSMC_PMIO_REQ_KEY_FROM_INDEX: {
			SMC_KEY key {0};
			auto result = keystore->readNameByIndex(state.key_index, key);
			vsmc_pmio_complete_key(&state, result, key);
			break;
		}
		case VSMC_PMIO_REQ_KEY_INFO: {
			SMC_DATA_SIZE size {0};
			SMC_KEY_TYPE type {0};
			SMC_KEY_ATTRIBUTES attr {0};
			auto result = keystore->getInfoByName(state.key, size, type, attr);
			vsmc_pmio_complete_key_info(&state, result, size, type, attr);
			break;
		}
		default:
			break;
	}
}

void SMCProtocolPMIO::writeData(uint8_t v) {
	handleRequest(vsmc_pmio_write_data(&state, v));
}

void SMCProtocolPMIO::writeCommand(SMC_COMMAND c) {
	if (state.status != SMC_STATUS_READY && state.status != SMC_STATUS_KEY_DONE)
		SYSLOG("pmio", "writecmd got unexpected state %02X for cmd %02X, resetting", state.status, c);
	vsmc_pmio_write_command(&state, c);
	if (state.result == SmcBadCommand)
		SYSLOG("pmio", "writecmd got unsupported cmd %02X", c);
}

uint8_t SMCProtocolPMIO::readData() {
	return vsmc_pmio_read_data(&state);
}

SMC_STATUS SMCProtocolPMIO::readStatus() {
	return state.status;
}

SMC_RESULT SMCProtocolPMIO::readResult() {
	return state.result;
}

void SMCProtocolPMIO::setInterrupt(SMC_EVENT_CODE code, const void *data, size_t dataSize) {
	//TODO: properly implement PMIO interrupts
	vsmc_pmio_interrupt(&state);
}

#else

void SMCProtocolPMIO::resetDevice() {
	currentResult = SmcSuccess;
	currentStatus = SMC_STATUS_READY;
	currentCommand = 0;
	currentKey = 0;
	currentKeyIndex = 0;
	currentSize = 0;
	resetBuffer();
}

void SMCProtocolPMIO::resetBuffer() {
	bzero(dataBuffer, dataSize);
	dataIndex = dataSize = 0;
}

void SMCProtocolPMIO::loadValueInBuffer() {
	resetBuffer();
	const VirtualSMCValue *value {nullptr};
	currentResult = VirtualSMC::getKeystore()->readValueByName(currentKey, value);
	if (currentResult == SmcSuccess) {
		auto src = value->get(dataSize);
		// A value larger than the buffer would be copied past dataBuffer (the Rust core refuses it too).
		if (dataSize == currentSize && dataSize <= SMC_MAX_DATA_SIZE) {
			lilu_os_memcpy(dataBuffer, src, dataSize);
			return;
		}
		currentResult = SmcKeySizeMismatch;
	}
	
	// currentSize is attacker-controlled (caller-declared KeyValue.size, up to 255),
	// but dataBuffer is only SMC_MAX_DATA_SIZE bytes. Clamp before storing it in the
	// dataSize member, otherwise readData() will read past the end of dataBuffer.
	dataSize = currentSize > SMC_MAX_DATA_SIZE ? SMC_MAX_DATA_SIZE : currentSize;
	bzero(dataBuffer, dataSize);
}

void SMCProtocolPMIO::loadKeyInBuffer() {
	resetBuffer();
	SMC_KEY key;
	dataSize = sizeof(SMC_KEY);
	currentResult = VirtualSMC::getKeystore()->readNameByIndex(currentKeyIndex, key);
	if (currentResult == SmcSuccess) {
		lilu_os_memcpy(dataBuffer, &key, dataSize);
	} else {
		bzero(dataBuffer, dataSize);
	}
}

void SMCProtocolPMIO::saveValueFromBuffer() {
	currentResult = VirtualSMC::getKeystore()->writeValueByName(currentKey, dataBuffer);
	resetBuffer();
}

void SMCProtocolPMIO::loadKeyInfoInBuffer() {
	resetBuffer();
	SMC_DATA_SIZE size;
	SMC_KEY_TYPE type;
	SMC_KEY_ATTRIBUTES attr;
	dataSize = sizeof(KeyInfo);
	currentResult = VirtualSMC::getKeystore()->getInfoByName(currentKey, size, type, attr);
	if (currentResult == SmcSuccess) {
		KeyInfo info {};
		info.type = type;
		info.size = size;
		info.attr = attr;
		lilu_os_memcpy(dataBuffer, &info, sizeof(info));
	} else {
		bzero(dataBuffer, dataSize);
	}
}

void SMCProtocolPMIO::writeData(uint8_t v) {
	// Any i/o removes got command flag
	currentStatus &= ~SMC_STATUS_GOT_COMMAND;
	
	// Ignore any further writing and hope for device reset by a cmd
	if (dataSize >= SMC_MAX_DATA_SIZE) {
		DBGTRACE("pmio", "writedata detected oob write %u to %u", dataSize, SMC_MAX_DATA_SIZE);
		//FIXME: find correct result
		currentResult = SmcSpuriousData;
		return;
	}
	
	// Simply ignore an unexpected write
	if (currentStatus != (SMC_STATUS_READY | SMC_STATUS_BUSY)) {
		DBGTRACE("pmio", "writedata invalid status %X", currentStatus);
		//FIXME: find correct result
		currentResult = SmcCommCollision;
		return;
	}
	
	dataBuffer[dataIndex++] = v;
	dataSize++;
	
	switch (currentCommand) {
		case SmcCmdReadValue:
			if (dataSize == sizeof(KeyValue)) {
				currentStatus |= SMC_STATUS_AWAITING_DATA;
				currentKey = reinterpret_cast<KeyValue *>(dataBuffer)->key;
				currentSize = reinterpret_cast<KeyValue *>(dataBuffer)->size;
				loadValueInBuffer();
			}
			break;
	
		case SmcCmdWriteValue:
			if (currentSize == dataSize) {
				currentStatus = SMC_STATUS_READY;
				saveValueFromBuffer();
			} else if (currentSize == 0 && dataSize == sizeof(KeyValue)) {
				currentKey = reinterpret_cast<KeyValue *>(dataBuffer)->key;
				currentSize = reinterpret_cast<KeyValue *>(dataBuffer)->size;
				resetBuffer();
			}
			break;
			
		case SmcCmdGetKeyFromIndex:
			if (dataSize == sizeof(SMC_KEY_INDEX)) {
				currentStatus |= SMC_STATUS_AWAITING_DATA;
				currentKeyIndex = OSSwapInt32(*reinterpret_cast<SMC_KEY_INDEX *>(dataBuffer));
				loadKeyInBuffer();
			}
			break;
			
		case SmcCmdGetKeyInfo:
			if (dataSize == sizeof(SMC_KEY)) {
				currentStatus |= SMC_STATUS_AWAITING_DATA;
				currentKey = reinterpret_cast<SMC_KEY *>(dataBuffer)[0];
				loadKeyInfoInBuffer();
			}
			break;
			
		case SmcCmdReset:
			if (dataSize == sizeof(SMC_RESET_MODE)) {
				currentStatus = SMC_STATUS_READY;
				currentResult = SmcSuccess;
				DBGLOG("pmio", "writedata reset cmd mode %02X", dataBuffer[0]);
			}
			break;
			
		default:
			// This should not be reachable
			PANIC("pmio", "writedata unimplemented cmd %04X", currentCommand);
	}
}

void SMCProtocolPMIO::writeCommand(SMC_COMMAND c) {
	// This is a fixup for mmio interrupts
	if (currentStatus == SMC_STATUS_KEY_DONE) {
		currentStatus = SMC_STATUS_READY;
	}
	
	if (currentStatus != SMC_STATUS_READY) {
		SYSLOG("pmio", "writecmd got unexpected state %02X for cmd %02X, resetting", currentStatus, c);
		// According to AppleSMC::smcSMCInABadState SMC could recover itself by a cmd in busy mode.
		// Apple uses SmcCmdReadValue here, but I think it might be anything.
		resetDevice();
		//FIXME: find correct result
		currentResult = SmcCommCollision;
		return;
	}
	
	resetDevice();
	switch (c) {
		case SmcCmdReadValue:
		case SmcCmdWriteValue:
		case SmcCmdGetKeyInfo:
		case SmcCmdGetKeyFromIndex:
		case SmcCmdReset:
			currentStatus |= SMC_STATUS_BUSY | SMC_STATUS_GOT_COMMAND;
			currentCommand = c;
			break;
		default:
			SYSLOG("pmio", "writecmd got unsupported cmd %02X", c);
			currentResult = SmcBadCommand;
	}
	
}

uint8_t SMCProtocolPMIO::readData() {
	// Any i/o removes got command flag
	currentStatus &= ~SMC_STATUS_GOT_COMMAND;
	
	if (dataIndex >= dataSize) {
		// Ignore any further reading and hope for device reset by a cmd
		DBGTRACE("pmio", "readdata detected oob read %u from %u", dataIndex, dataSize);
		//FIXME: find correct result
		currentResult = SmcSpuriousData;
		return 0;
	}
	
	uint8_t r = dataBuffer[dataIndex++];
	
	// Simply ignore an unexpected read
	if (currentStatus != (SMC_STATUS_READY | SMC_STATUS_AWAITING_DATA | SMC_STATUS_BUSY)) {
		DBGTRACE("pmio", "readdata invalid status %X", currentStatus);
		//FIXME: find correct result
		currentResult = SmcCommCollision;
		return 0;
	}
	
	switch (currentCommand) {
		case SmcCmdReadValue:
		case SmcCmdGetKeyFromIndex:
		case SmcCmdGetKeyInfo:
			if (dataIndex == dataSize)
				currentStatus = SMC_STATUS_READY;
			break;
			
		default:
			// This should not be reachable
			PANIC("pmio", "readdata unimplemented cmd %04X", currentCommand);
	}
	
	return r;
}

SMC_STATUS SMCProtocolPMIO::readStatus() {
	return currentStatus;
}

SMC_RESULT SMCProtocolPMIO::readResult() {
	return currentResult;
}

void SMCProtocolPMIO::setInterrupt(SMC_EVENT_CODE code, const void *data, size_t dataSize) {
	//TODO: properly implement PMIO interrupts
	currentStatus = SMC_STATUS_READY;
}

#endif /* VSMC_RUST */
