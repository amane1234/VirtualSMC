// Stand-ins for what kern_pmio.cpp uses from the kernel, Lilu and VirtualSMC, so the host test builds without
// MacKernelSDK: logging, memory helpers and a keystore with the same interface as VirtualSMCKeystore.

#ifndef PMIO_COMPAT_H
#define PMIO_COMPAT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <vector>

#include "../VirtualSMCSDK/AppleSmcBridge.hpp"

#define PACKED __attribute__((packed))
#define PAGE_SIZE 4096
#define DBGTRACE(...) do { } while (0)
#define DBGLOG(...) do { } while (0)
#define SYSLOG(...) do { } while (0)
#define PANIC(mod, ...) do { fprintf(stderr, "PANIC " mod ": " __VA_ARGS__); fprintf(stderr, "\n"); abort(); } while (0)
#define lilu_os_memcpy memcpy
static inline uint32_t OSSwapInt32(uint32_t v) { return __builtin_bswap32(v); }

namespace SMCInfo { struct Memory { size_t start, size; int prot; }; }

// a value of a key: get() as in VirtualSMCValue
struct VirtualSMCValue {
	SMC_DATA_SIZE size {};
	SMC_DATA data[SMC_MAX_DATA_SIZE] {};
	const SMC_DATA *get(SMC_DATA_SIZE &sz) const { sz = size; return data; }
};

// A keystore with the four calls the protocol uses. Lookups that fail return the codes VirtualSMCKeystore returns.
struct FakeKeystore {
	struct Key { SMC_KEY name; SMC_KEY_TYPE type; SMC_KEY_ATTRIBUTES attr; VirtualSMCValue value; };
	std::vector<Key> keys;
	std::vector<std::vector<uint8_t>> writes; // key and the bytes written, per write

	Key *find(SMC_KEY k) { for (auto &e : keys) if (e.name == k) return &e; return nullptr; }

	SMC_RESULT readValueByName(SMC_KEY k, const VirtualSMCValue *&value) {
		auto e = find(k);
		if (!e) return SmcNotFound;
		if (!(e->attr & SMC_KEY_ATTRIBUTE_READ)) return SmcNotReadable;
		value = &e->value;
		return SmcSuccess;
	}
	SMC_RESULT readNameByIndex(SMC_KEY_INDEX idx, SMC_KEY &key) {
		if (idx >= keys.size()) return SmcKeyIndexRangeError;
		key = keys[idx].name;
		return SmcSuccess;
	}
	SMC_RESULT writeValueByName(SMC_KEY k, const SMC_DATA *data) {
		auto e = find(k);
		if (!e) return SmcNotFound;
		if (!(e->attr & SMC_KEY_ATTRIBUTE_WRITE)) return SmcNotWritable;
		// VirtualSMCValue::update() takes value->size bytes
		memcpy(e->value.data, data, e->value.size);
		std::vector<uint8_t> w(reinterpret_cast<uint8_t *>(&k), reinterpret_cast<uint8_t *>(&k) + 4);
		w.insert(w.end(), data, data + e->value.size);
		writes.push_back(w);
		return SmcSuccess;
	}
	SMC_RESULT getInfoByName(SMC_KEY k, SMC_DATA_SIZE &size, SMC_KEY_TYPE &type, SMC_KEY_ATTRIBUTES &attr) {
		auto e = find(k);
		if (!e) return SmcNotFound;
		size = e->value.size; type = e->type; attr = e->attr;
		return SmcSuccess;
	}
};

// VirtualSMC::getKeystore(): the test points it at the keystore of the side it runs
struct VirtualSMC {
	static FakeKeystore *current;
	static FakeKeystore *getKeystore() { return current; }
};
FakeKeystore *VirtualSMC::current = nullptr;

#endif /* PMIO_COMPAT_H */
