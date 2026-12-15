//
//  kern_vsmc_core.h
//  VirtualSMC
//
//  The SMC port I/O protocol of SMCProtocolPMIO (the data, command and status registers and the data buffer
//  behind them), implemented in Rust (VirtualSMCCoreRust, linked as target/obj/vsmc_core.o into the x86_64
//  slice). The 32-bit (ACID32) slice, and a build with VSMC_RUST=NO, keep the C++ in kern_pmio.cpp.
//  Tests/PmioDiff.cpp compares the two.
//
//  The bytes come from AppleSMC on behalf of user space, so keys, sizes and indexes are untrusted: every buffer
//  access is checked. The keystore stays in C++: vsmc_pmio_write_data() returns the lookup a completed request
//  needs, and the caller answers it with the matching vsmc_pmio_complete_*() before the next byte.
//

#ifndef kern_vsmc_core_h
#define kern_vsmc_core_h

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VSMC_PMIO_MAX_DATA 120 /* SMC_MAX_DATA_SIZE */

typedef struct {
	uint8_t command;    /* currentCommand */
	uint8_t status;     /* currentStatus */
	uint8_t result;     /* currentResult */
	uint8_t size;       /* currentSize: the value size the client declared */
	uint8_t data_index; /* dataIndex */
	uint8_t data_size;  /* dataSize */
	uint8_t reserved[2];
	uint32_t key;       /* currentKey */
	uint32_t key_index; /* currentKeyIndex */
	uint8_t buffer[VSMC_PMIO_MAX_DATA]; /* dataBuffer */
} vsmc_pmio;

/* What vsmc_pmio_write_data() asks the caller to do before the next byte */
#define VSMC_PMIO_REQ_NONE           0
#define VSMC_PMIO_REQ_READ_VALUE     1 /* readValueByName(key), then vsmc_pmio_complete_read() */
#define VSMC_PMIO_REQ_WRITE_VALUE    2 /* writeValueByName(key, buffer), then vsmc_pmio_complete_write() */
#define VSMC_PMIO_REQ_KEY_FROM_INDEX 3 /* readNameByIndex(key_index), then vsmc_pmio_complete_key() */
#define VSMC_PMIO_REQ_KEY_INFO       4 /* getInfoByName(key), then vsmc_pmio_complete_key_info() */

/* The state after power on: ready, no command, an empty buffer. */
void vsmc_pmio_init(vsmc_pmio *p);
void vsmc_pmio_write_command(vsmc_pmio *p, uint8_t command);
uint32_t vsmc_pmio_write_data(vsmc_pmio *p, uint8_t value);
uint8_t vsmc_pmio_read_data(vsmc_pmio *p);
/* value: the key's value when result is SmcSuccess (size bytes), otherwise NULL */
void vsmc_pmio_complete_read(vsmc_pmio *p, uint8_t result, const uint8_t *value, size_t size);
void vsmc_pmio_complete_write(vsmc_pmio *p, uint8_t result);
void vsmc_pmio_complete_key(vsmc_pmio *p, uint8_t result, uint32_t key);
void vsmc_pmio_complete_key_info(vsmc_pmio *p, uint8_t result, uint8_t size, uint32_t type, uint8_t attr);
/* setInterrupt() */
void vsmc_pmio_interrupt(vsmc_pmio *p);

#ifdef __cplusplus
}
#endif

#endif /* kern_vsmc_core_h */
