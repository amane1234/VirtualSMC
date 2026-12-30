# Host tests of VirtualSMCCoreRust against the C++ it replaced (PmioReference.hpp, from the master branch).
#   make -C Tests test                 # needs cargo (rustup) on PATH
#   make -C Tests test CASES=200000
#   make -C Tests test_superio test_battery   # the SuperIO and battery cores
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

SBAT = ../Sensors/SMCBatteryManager
SBAT_FUNCTIONS = grep -o 'sbat_[a-z_]*(' $(SBAT)/kern_sbat_core.h | tr -d '(' | sort -u

build/sbat-object: $(wildcard ../SMCBatteryCoreRust/src/*.rs) ../SMCBatteryCoreRust/build-object.sh
	cd ../SMCBatteryCoreRust && ./build-object.sh
	mkdir -p build && touch $@

# kern_sbat_core.cpp under ref_ names, so that it links next to the Rust object
build/ref_sbat_names.h: $(SBAT)/kern_sbat_core.h
	mkdir -p build
	$(SBAT_FUNCTIONS) | sed 's/.*/#define & ref_&/' > $@

build/ref_sbat_decls.h: $(SBAT)/kern_sbat_core.h
	mkdir -p build
	$(SBAT_FUNCTIONS) | sed 's/.*/extern "C" decltype(&) ref_&;/' > $@

build/sbat_ref.o: $(SBAT)/kern_sbat_core.cpp $(SBAT)/kern_sbat_core.h $(SBAT)/BatteryManagerState.hpp build/ref_sbat_names.h
	$(CXX) $(CXXFLAGS) -include build/ref_sbat_names.h -c $< -o $@

build/battery_diff: BatteryDiff.cpp build/sbat_ref.o build/ref_sbat_decls.h build/sbat-object
	$(CXX) $(CXXFLAGS) -Ibuild BatteryDiff.cpp build/sbat_ref.o ../SMCBatteryCoreRust/target/obj/sbat_core.o -o $@

# SMCBatteryCoreRust against kern_sbat_core.cpp
test_battery: build/battery_diff
	cd ../SMCBatteryCoreRust && cargo test --lib
	CASES=$(CASES) ./build/battery_diff

# SMCDellSensors: the fan curve and the DPTF policy
test_fancurve test_dptf:
	mkdir -p build
	$(CXX) $(CXXFLAGS) $(if $(filter test_dptf,$@),DptfTest.cpp,FanCurveTest.cpp) -o build/$@
	./build/$@

test: build/pmio_diff
	cd ../VirtualSMCCoreRust && cargo test --lib
	CASES=$(CASES) ./build/pmio_diff

clean:
	rm -rf build ../VirtualSMCCoreRust/target ../SMCSuperIOCoreRust/target ../SMCBatteryCoreRust/target

.PHONY: all test test_superio test_battery test_fancurve test_dptf clean
