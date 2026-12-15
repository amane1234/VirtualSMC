// Differential test of the Rust SMC port I/O protocol (VirtualSMCCoreRust through SMCProtocolPMIO with
// VSMC_RUST) against SMCProtocolPMIO of the master branch (PmioReference.hpp), under ASan/UBSan.
//
// Both run the same random sequences of command writes, data writes, data reads and interrupts against two
// identical keystores; after every step the status, the result, every byte read, and every keystore write must
// be the same. The sequences mix well-formed requests (a command, then the key and size or index bytes, then the
// reads or the value bytes) with random bytes, wrong commands and reads or writes at the wrong time.
//
//   make -C Tests test            (CASES=n changes the number of sequences)

#include "PmioReference.hpp"
#include "../VirtualSMC/kern_vsmc_core.h"

// SMCProtocolPMIO with VSMC_RUST (rust-core: kern_pmio.hpp), its methods taken from kern_pmio.cpp by the Makefile
class RustPMIO {
	vsmc_pmio state;
	void handleRequest(uint32_t request);
public:
	RustPMIO() {
		vsmc_pmio_init(&state);
	}
	void writeData(uint8_t v);
	void writeCommand(SMC_COMMAND c);
	uint8_t readData();
	SMC_STATUS readStatus();
	SMC_RESULT readResult();
	void setInterrupt(SMC_EVENT_CODE code, const void *data, size_t dataSize);
};
#include "build/PmioRust.inc"

static uint64_t g_seed = 0x9e3779b97f4a7c15ull;
static uint64_t rnd() {
	g_seed ^= g_seed << 13; g_seed ^= g_seed >> 7; g_seed ^= g_seed << 17;
	return g_seed * 0x2545F4914F6CDD1Dull;
}
static uint32_t below(uint32_t n) { return n ? (uint32_t)(rnd() % n) : 0; }
static bool chance(uint32_t pct) { return below(100) < pct; }

static long g_checks = 0, g_fail = 0;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { if (g_fail++ < 20) { fprintf(stderr, "FAIL %s:%d: %s  ", __FILE__, __LINE__, #cond); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } } while (0)

static FakeKeystore makeKeystore() {
	FakeKeystore ks;
	size_t n = 1 + below(40);
	for (size_t i = 0; i < n; i++) {
		FakeKeystore::Key k {};
		k.name = (uint32_t)rnd();
		k.type = (uint32_t)rnd();
		k.attr = (SMC_KEY_ATTRIBUTES)rnd();
		k.value.size = (SMC_DATA_SIZE)(chance(90) ? below(33) : below(SMC_MAX_DATA_SIZE + 1));
		for (size_t j = 0; j < k.value.size; j++) k.value.data[j] = (SMC_DATA)rnd();
		ks.keys.push_back(k);
	}
	return ks;
}

static const SMC_COMMAND kCommands[] = {SmcCmdReadValue, SmcCmdWriteValue, SmcCmdGetKeyFromIndex, SmcCmdGetKeyInfo, SmcCmdReset};

struct Pair {
	RefPMIO ref;
	RustPMIO rust;
	FakeKeystore ksRef, ksRust;
	long step = 0;

	template <typename F, typename G> void both(F f, G g) {
		VirtualSMC::current = &ksRef;
		auto a = f();
		VirtualSMC::current = &ksRust;
		auto b = g();
		step++;
		CHECK(a == b, "step %ld: returned %d vs %d", step, (int)a, (int)b);
		CHECK(ref.readStatus() == rust.readStatus(), "step %ld: status %02X vs %02X", step, ref.readStatus(), rust.readStatus());
		CHECK(ref.readResult() == rust.readResult(), "step %ld: result %u vs %u", step, ref.readResult(), rust.readResult());
		CHECK(ksRef.writes == ksRust.writes, "step %ld: keystore writes differ", step);
	}
	void command(SMC_COMMAND c) { both([&] { ref.writeCommand(c); return 0; }, [&] { rust.writeCommand(c); return 0; }); }
	void data(uint8_t v) { both([&] { ref.writeData(v); return 0; }, [&] { rust.writeData(v); return 0; }); }
	void read() { both([&] { return ref.readData(); }, [&] { return rust.readData(); }); }
	void interrupt() { both([&] { ref.setInterrupt(SmcEventKeyDone, nullptr, 0); return 0; }, [&] { rust.setInterrupt(SmcEventKeyDone, nullptr, 0); return 0; }); }
	void bytes(const uint8_t *p, size_t n) { for (size_t i = 0; i < n; i++) data(p[i]); }
};

// a key of the keystore, or sometimes one it does not have
static SMC_KEY pickKey(const FakeKeystore &ks) {
	return chance(85) ? ks.keys[below((uint32_t)ks.keys.size())].name : (SMC_KEY)rnd();
}

static void runSequence(long ops) {
	Pair p;
	p.ksRef = makeKeystore();
	p.ksRust = p.ksRef;

	for (long i = 0; i < ops; i++) {
		uint32_t kind = below(100);
		if (kind < 55) {
			// a request in its usual shape, with some of it wrong
			SMC_COMMAND c = chance(95) ? kCommands[below(5)] : (SMC_COMMAND)rnd();
			p.command(c);
			SMC_KEY key = pickKey(p.ksRef);
			auto k = p.ksRef.find(key);
			uint8_t size = k && chance(80) ? k->value.size : (uint8_t)(chance(50) ? below(40) : rnd());
			switch (c) {
				case SmcCmdReadValue:
				case SmcCmdWriteValue: {
					uint8_t hdr[5];
					memcpy(hdr, &key, 4);
					hdr[4] = size;
					p.bytes(hdr, chance(95) ? 5 : below(5));
					if (c == SmcCmdReadValue) {
						for (uint32_t j = 0, n = size + below(3); j < n; j++) p.read();
					} else {
						for (uint32_t j = 0, n = chance(90) ? size : below(130); j < n; j++) p.data((uint8_t)rnd());
					}
					break;
				}
				case SmcCmdGetKeyFromIndex: {
					uint32_t idx = __builtin_bswap32(chance(80) ? below((uint32_t)p.ksRef.keys.size() + 2) : (uint32_t)rnd());
					p.bytes(reinterpret_cast<uint8_t *>(&idx), chance(95) ? 4 : below(4));
					for (uint32_t j = 0, n = 4 + below(3); j < n; j++) p.read();
					break;
				}
				case SmcCmdGetKeyInfo:
					p.bytes(reinterpret_cast<uint8_t *>(&key), chance(95) ? 4 : below(4));
					for (uint32_t j = 0, n = 6 + below(3); j < n; j++) p.read();
					break;
				case SmcCmdReset:
					p.data((uint8_t)rnd());
					break;
				default:
					break;
			}
		} else if (kind < 70) {
			p.data((uint8_t)rnd());
		} else if (kind < 85) {
			p.read();
		} else if (kind < 95) {
			p.command(chance(80) ? kCommands[below(5)] : (SMC_COMMAND)rnd());
		} else {
			p.interrupt();
		}
	}
}

int main() {
	long cases = getenv("CASES") ? atol(getenv("CASES")) : 20000;
	for (long i = 0; i < cases; i++) runSequence(1 + below(chance(10) ? 400 : 60));
	printf("pmio: %ld checks, %ld failures\n", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
