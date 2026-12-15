// SMCProtocolPMIO as it was on the master branch (kern_pmio.hpp and kern_pmio.cpp, copied unchanged but for the
// class name RefPMIO), for the host test PmioDiff.cpp. PmioCompat.h stands in for the kernel, Lilu and the
// keystore.

#ifndef PMIO_REFERENCE_HPP
#define PMIO_REFERENCE_HPP

#include "PmioCompat.h"

// ---- master: kern_pmio.hpp
class RefPMIO {
	/**
	 *  Key info
	 */
	struct PACKED KeyInfo {
		SMC_DATA_SIZE size;
		SMC_KEY_TYPE type;
		SMC_KEY_ATTRIBUTES attr;
	};
	
	/**
	 *  Key with value len
	 */
	struct PACKED KeyValue {
		SMC_KEY key;
		SMC_DATA_SIZE size;
	};
	
	/**
	 *  Command being executed
	 */
	SMC_COMMAND currentCommand {};
	
	/**
	 *  Device status
	 */
	SMC_STATUS currentStatus {SMC_STATUS_READY};
	
	/**
	 *  Device response if any
	 */
	SMC_RESULT currentResult {SmcSuccess};
	
	/**
	 *  Key being worked with
	 */
	SMC_KEY currentKey {};
	
	/**
	 *  Key index being worked with
	 */
	SMC_KEY_INDEX currentKeyIndex {};
	
	/**
	 *  Value length being worked with
	 */
	SMC_DATA_SIZE currentSize {};
	
	/**
	 *  Device data buffer, contains any i/o information (keys, values, etc.)
	 *  All the values seem to fit 32 bytes
	 */
	SMC_DATA dataBuffer[SMC_MAX_DATA_SIZE] {};
	
	/**
	 *  Device data buffer position relevant for i/o
	 */
	SMC_DATA_SIZE dataIndex {};
	
	/**
	 *  Device data buffer size
	 */
	SMC_DATA_SIZE dataSize {};
	
	/**
	 *  Completely resets device state
	 */
	void resetDevice();
	
	/**
	 *  Resets device data buffer and erases it
	 */
	void resetBuffer();
	
	/**
	 *  Loads key value in data buffer and updates the status
	 */
	void loadValueInBuffer();
	
	/**
	 *  Saves key value from data buffer and updates the status
	 */
	void saveValueFromBuffer();
	
	/**
	 *  Loads key in data buffer by key index
	 */
	void loadKeyInBuffer();
	
	/**
	 *  Loads key info in data buffer
	 */
	void loadKeyInfoInBuffer();

public:
	
	/**
	 *  Protocol i/o area size
	 */
	static constexpr size_t WindowSize {SMC_PORT_LENGTH};
	
	/**
	 *  Protocol i/o area alignment requirements
	 */
	static constexpr size_t WindowAlign {PAGE_SIZE};
	
	/**
	 *  Protocol i/o area allocation requirements
	 */
	static constexpr size_t WindowAllocSize {PAGE_SIZE};
	
	/**
	 *  Protocol i/o area region memory info rules
	 */
	static const SMCInfo::Memory MemoryInfo[];
	
	/**
	 *  Protocol i/o area region memory info rule entry num
	 */
	static const size_t MemoryInfoSize;
	
	/**
	 *  Write operation on data port
	 *
	 *  @param v  value written
	 */
	void writeData(uint8_t v);
	
	/**
	 *  Write operation on command port
	 *
	 *  @param c  command written
	 */
	void writeCommand(SMC_COMMAND c);
	
	/**
	 *  Read operation on data port
	 *
	 *  @return value read
	 */
	uint8_t readData();
	
	/**
	 *  Read operation on status (command) port
	 *
	 *  @return device status
	 */
	SMC_STATUS readStatus();
	
	/**
	 *  Read operation on result port
	 *
	 *  @return device response
	 */
	SMC_RESULT readResult();
	
	/**
	 *  Prepare for interrupt handling
	 *
	 *  @param code     event code
	 *  @param data     event data (optional)
	 *  @param dataSize event data size (optional)
	 */
	void setInterrupt(SMC_EVENT_CODE code, const void *data, size_t dataSize);
};


// ---- master: kern_pmio.cpp
void RefPMIO::resetDevice() {
	currentResult = SmcSuccess;
	currentStatus = SMC_STATUS_READY;
	currentCommand = 0;
	currentKey = 0;
	currentKeyIndex = 0;
	currentSize = 0;
	resetBuffer();
}

void RefPMIO::resetBuffer() {
	bzero(dataBuffer, dataSize);
	dataIndex = dataSize = 0;
}

void RefPMIO::loadValueInBuffer() {
	resetBuffer();
	const VirtualSMCValue *value {nullptr};
	currentResult = VirtualSMC::getKeystore()->readValueByName(currentKey, value);
	if (currentResult == SmcSuccess) {
		auto src = value->get(dataSize);
		if (dataSize == currentSize) {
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

void RefPMIO::loadKeyInBuffer() {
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

void RefPMIO::saveValueFromBuffer() {
	currentResult = VirtualSMC::getKeystore()->writeValueByName(currentKey, dataBuffer);
	resetBuffer();
}

void RefPMIO::loadKeyInfoInBuffer() {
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

void RefPMIO::writeData(uint8_t v) {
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

void RefPMIO::writeCommand(SMC_COMMAND c) {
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

uint8_t RefPMIO::readData() {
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

SMC_STATUS RefPMIO::readStatus() {
	return currentStatus;
}

SMC_RESULT RefPMIO::readResult() {
	return currentResult;
}

void RefPMIO::setInterrupt(SMC_EVENT_CODE code, const void *data, size_t dataSize) {
	//TODO: properly implement PMIO interrupts
	currentStatus = SMC_STATUS_READY;
}


#endif /* PMIO_REFERENCE_HPP */
