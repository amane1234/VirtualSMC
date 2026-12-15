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

test: build/pmio_diff
	cd ../VirtualSMCCoreRust && cargo test --lib
	CASES=$(CASES) ./build/pmio_diff

clean:
	rm -rf build ../VirtualSMCCoreRust/target

.PHONY: all test clean
