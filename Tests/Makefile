# Host tests of VirtualSMCCoreRust against the C++ it replaced (PmioReference.hpp, from the master branch).
#   make -C Tests test                 # needs cargo (rustup) on PATH
#   make -C Tests test CASES=200000
CXX ?= c++
CASES ?= 20000
# alignment: the original reads the key from its byte buffer through an SMC_KEY pointer (unaligned, fine on x86)
SAN = -fsanitize=address,undefined -fno-sanitize=alignment -fno-sanitize-recover=undefined
CXXFLAGS = -std=c++17 -g -O1 -Wall -Wextra -Wno-unused-parameter $(SAN)
RUST_OBJ = ../VirtualSMCCoreRust/target/obj/vsmc_core.o
RUST_SRC = $(wildcard ../VirtualSMCCoreRust/src/*.rs)

all: test

build/rust-object: $(RUST_SRC) ../VirtualSMCCoreRust/build-object.sh
	cd ../VirtualSMCCoreRust && ./build-object.sh
	mkdir -p build && touch $@

# the methods of SMCProtocolPMIO with VSMC_RUST, as kern_pmio.cpp has them now
build/PmioRust.inc: ../VirtualSMC/kern_pmio.cpp
	mkdir -p build
	awk '/^void SMCProtocolPMIO::handleRequest/ {on = 1} on && /^#else/ {exit} on' $< | sed 's/SMCProtocolPMIO::/RustPMIO::/g' > $@
	grep -q 'RustPMIO::handleRequest' $@

build/pmio_diff: PmioDiff.cpp PmioReference.hpp PmioCompat.h ../VirtualSMC/kern_vsmc_core.h build/PmioRust.inc build/rust-object
	$(CXX) $(CXXFLAGS) PmioDiff.cpp $(RUST_OBJ) -o $@

build/ssio-object: $(wildcard ../SMCSuperIOCoreRust/src/*.rs) ../SMCSuperIOCoreRust/build-object.sh
	cd ../SMCSuperIOCoreRust && ./build-object.sh
	mkdir -p build && touch $@

build/superio_diff: SuperIODiff.cpp SuperIOReference.hpp ../Sensors/SMCSuperIO/kern_ssio_core.h build/ssio-object
	# float-cast-overflow: the original converts out-of-range floats (a fan count of 1 gives 1.5e6 as int16); the Rust code
	# reproduces what x86_64 does with them
	$(CXX) $(CXXFLAGS) -fno-sanitize=float-cast-overflow SuperIODiff.cpp ../SMCSuperIOCoreRust/target/obj/ssio_core.o -o $@

# SMCSuperIOCoreRust against the C++ of the SuperIO devices (SuperIOReference.hpp)
test_superio: build/superio_diff
	cd ../SMCSuperIOCoreRust && cargo test --lib
	CASES=$(CASES) ./build/superio_diff

build/battery_trust: BatteryTrust.cpp ../Sensors/SMCBatteryManager/BatteryManagerState.hpp
	mkdir -p build
	$(CXX) $(CXXFLAGS) BatteryTrust.cpp -o $@

test_battery: build/battery_trust
	./build/battery_trust

test: build/pmio_diff
	cd ../VirtualSMCCoreRust && cargo test --lib
	CASES=$(CASES) ./build/pmio_diff

clean:
	rm -rf build ../VirtualSMCCoreRust/target ../SMCSuperIOCoreRust/target

.PHONY: all test test_superio test_battery clean
