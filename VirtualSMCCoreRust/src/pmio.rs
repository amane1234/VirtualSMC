//! The SMC port I/O protocol of SMCProtocolPMIO (kern_pmio.cpp): the command, data and status registers that
//! AppleSMC drives byte by byte, and the data buffer behind them.
//!
//! The bytes come from AppleSMC, which passes on requests from user space (the AppleSMC user client), so every
//! key, size and index in them is untrusted. Here every buffer access is checked. The keystore stays in C++:
//! when a request is complete, write_data() returns what to look up, and the caller passes the answer to one
//! of the complete_*() functions before the next byte.
//!
//! Same behaviour as kern_pmio.cpp, step for step (Tests/PmioDiff.cpp compares the two), except:
//!   - where kern_pmio.cpp panics the kernel ("unimplemented cmd", which no byte sequence reaches), the byte is
//!     refused with SmcCommCollision;
//!   - a value of more than SMC_MAX_DATA_SIZE bytes (no key has one) is answered with SmcKeySizeMismatch instead
//!     of being copied past the buffer.

/// SMC_MAX_DATA_SIZE
pub const MAX_DATA: usize = 120;

// AppleSmc.h
pub const STATUS_AWAITING_DATA: u8 = 0x01;
pub const STATUS_BUSY: u8 = 0x04;
pub const STATUS_GOT_COMMAND: u8 = 0x08;
pub const STATUS_KEY_DONE: u8 = 0x20;
pub const STATUS_READY: u8 = 0x40;

pub const CMD_READ_VALUE: u8 = 0x10;
pub const CMD_WRITE_VALUE: u8 = 0x11;
pub const CMD_GET_KEY_FROM_INDEX: u8 = 0x12;
pub const CMD_GET_KEY_INFO: u8 = 0x13;
pub const CMD_RESET: u8 = 0x14;

pub const SUCCESS: u8 = 0;
pub const COMM_COLLISION: u8 = 128;
pub const SPURIOUS_DATA: u8 = 129;
pub const BAD_COMMAND: u8 = 130;
pub const KEY_SIZE_MISMATCH: u8 = 135;

/// struct KeyValue: the key (4 bytes, host order) and the value size
const KEY_VALUE: u8 = 5;
/// SMC_KEY, SMC_KEY_INDEX
const KEY: u8 = 4;
/// struct KeyInfo: size, type (4 bytes, host order), attributes
const KEY_INFO: u8 = 6;

/// What the caller must look up in the keystore before the next byte (vsmc_pmio_request in kern_vsmc_core.h).
pub const REQ_NONE: u32 = 0;
/// readValueByName(key), then complete_read()
pub const REQ_READ_VALUE: u32 = 1;
/// writeValueByName(key, buffer), then complete_write()
pub const REQ_WRITE_VALUE: u32 = 2;
/// readNameByIndex(key_index), then complete_key()
pub const REQ_KEY_FROM_INDEX: u32 = 3;
/// getInfoByName(key), then complete_key_info()
pub const REQ_KEY_INFO: u32 = 4;

/// vsmc_pmio in kern_vsmc_core.h: the fields of SMCProtocolPMIO.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Pmio {
    pub command: u8,
    pub status: u8,
    pub result: u8,
    /// currentSize: the value size the client declared
    pub size: u8,
    pub data_index: u8,
    pub data_size: u8,
    pub reserved: [u8; 2],
    pub key: u32,
    pub key_index: u32,
    pub buffer: [u8; MAX_DATA],
}

impl Default for Pmio {
    fn default() -> Self {
        Pmio {
            command: 0,
            status: STATUS_READY,
            result: SUCCESS,
            size: 0,
            data_index: 0,
            data_size: 0,
            reserved: [0; 2],
            key: 0,
            key_index: 0,
            buffer: [0; MAX_DATA],
        }
    }
}

impl Pmio {
    /// resetDevice()
    pub fn reset_device(&mut self) {
        self.result = SUCCESS;
        self.status = STATUS_READY;
        self.command = 0;
        self.key = 0;
        self.key_index = 0;
        self.size = 0;
        self.reset_buffer();
    }

    /// resetBuffer(): erases the bytes in use (only those) and empties the buffer
    fn reset_buffer(&mut self) {
        let n = (self.data_size as usize).min(MAX_DATA);
        self.buffer[..n].fill(0);
        self.data_index = 0;
        self.data_size = 0;
    }

    fn key_at_start(&self) -> u32 {
        u32::from_ne_bytes([self.buffer[0], self.buffer[1], self.buffer[2], self.buffer[3]])
    }

    /// writeCommand()
    pub fn write_command(&mut self, c: u8) {
        // a fixup for mmio interrupts
        if self.status == STATUS_KEY_DONE {
            self.status = STATUS_READY;
        }
        if self.status != STATUS_READY {
            // AppleSMC recovers a busy SMC with a command
            self.reset_device();
            self.result = COMM_COLLISION;
            return;
        }
        self.reset_device();
        match c {
            CMD_READ_VALUE | CMD_WRITE_VALUE | CMD_GET_KEY_INFO | CMD_GET_KEY_FROM_INDEX | CMD_RESET => {
                self.status |= STATUS_BUSY | STATUS_GOT_COMMAND;
                self.command = c;
            }
            _ => self.result = BAD_COMMAND,
        }
    }

    /// writeData(): returns the keystore request the byte completes, if any
    pub fn write_data(&mut self, v: u8) -> u32 {
        // any i/o removes the got command flag
        self.status &= !STATUS_GOT_COMMAND;

        // ignore any further writing and hope for a device reset by a command
        if self.data_size as usize >= MAX_DATA {
            self.result = SPURIOUS_DATA;
            return REQ_NONE;
        }
        // simply ignore an unexpected write
        if self.status != (STATUS_READY | STATUS_BUSY) {
            self.result = COMM_COLLISION;
            return REQ_NONE;
        }
        // data_index never passes data_size; keep the write in the buffer regardless
        let Some(slot) = self.buffer.get_mut(self.data_index as usize) else {
            self.result = SPURIOUS_DATA;
            return REQ_NONE;
        };
        *slot = v;
        self.data_index += 1;
        self.data_size += 1;

        match self.command {
            CMD_READ_VALUE => {
                if self.data_size == KEY_VALUE {
                    self.status |= STATUS_AWAITING_DATA;
                    self.key = self.key_at_start();
                    self.size = self.buffer[4];
                    // loadValueInBuffer() empties the buffer before the lookup
                    self.reset_buffer();
                    return REQ_READ_VALUE;
                }
            }
            CMD_WRITE_VALUE => {
                if self.size == self.data_size {
                    self.status = STATUS_READY;
                    return REQ_WRITE_VALUE;
                } else if self.size == 0 && self.data_size == KEY_VALUE {
                    self.key = self.key_at_start();
                    self.size = self.buffer[4];
                    self.reset_buffer();
                }
            }
            CMD_GET_KEY_FROM_INDEX => {
                if self.data_size == KEY {
                    self.status |= STATUS_AWAITING_DATA;
                    // the index is big endian
                    self.key_index = u32::from_be_bytes([self.buffer[0], self.buffer[1], self.buffer[2], self.buffer[3]]);
                    self.reset_buffer();
                    return REQ_KEY_FROM_INDEX;
                }
            }
            CMD_GET_KEY_INFO => {
                if self.data_size == KEY {
                    self.status |= STATUS_AWAITING_DATA;
                    self.key = self.key_at_start();
                    self.reset_buffer();
                    return REQ_KEY_INFO;
                }
            }
            CMD_RESET => {
                if self.data_size == 1 {
                    self.status = STATUS_READY;
                    self.result = SUCCESS;
                }
            }
            // not reachable: data is only accepted after a supported command (kern_pmio.cpp panics here)
            _ => self.result = COMM_COLLISION,
        }
        REQ_NONE
    }

    /// readData()
    pub fn read_data(&mut self) -> u8 {
        // any i/o removes the got command flag
        self.status &= !STATUS_GOT_COMMAND;

        if self.data_index >= self.data_size {
            // ignore any further reading and hope for a device reset by a command
            self.result = SPURIOUS_DATA;
            return 0;
        }
        let Some(&r) = self.buffer.get(self.data_index as usize) else {
            self.result = SPURIOUS_DATA;
            return 0;
        };
        self.data_index += 1;

        // simply ignore an unexpected read
        if self.status != (STATUS_READY | STATUS_AWAITING_DATA | STATUS_BUSY) {
            self.result = COMM_COLLISION;
            return 0;
        }
        match self.command {
            CMD_READ_VALUE | CMD_GET_KEY_FROM_INDEX | CMD_GET_KEY_INFO => {
                if self.data_index == self.data_size {
                    self.status = STATUS_READY;
                }
                r
            }
            // not reachable: only these commands wait for reads (kern_pmio.cpp panics here)
            _ => {
                self.result = COMM_COLLISION;
                0
            }
        }
    }

    /// The answer to REQ_READ_VALUE: the keystore's result and, on success, the value.
    pub fn complete_read(&mut self, result: u8, value: &[u8]) {
        self.result = result;
        if result == SUCCESS {
            if value.len() == self.size as usize && value.len() <= MAX_DATA {
                self.buffer[..value.len()].copy_from_slice(value);
                self.data_size = value.len() as u8;
                return;
            }
            self.result = KEY_SIZE_MISMATCH;
        }
        // the client still reads as many bytes as it asked for, as zeros
        let n = (self.size as usize).min(MAX_DATA);
        self.data_size = n as u8;
        self.buffer[..n].fill(0);
    }

    /// The answer to REQ_WRITE_VALUE.
    pub fn complete_write(&mut self, result: u8) {
        self.result = result;
        self.reset_buffer();
    }

    /// The answer to REQ_KEY_FROM_INDEX.
    pub fn complete_key(&mut self, result: u8, key: u32) {
        self.data_size = KEY;
        self.result = result;
        let bytes = if result == SUCCESS { key.to_ne_bytes() } else { [0; 4] };
        self.buffer[..4].copy_from_slice(&bytes);
    }

    /// The answer to REQ_KEY_INFO.
    pub fn complete_key_info(&mut self, result: u8, size: u8, ty: u32, attr: u8) {
        self.data_size = KEY_INFO;
        self.result = result;
        let mut info = [0u8; KEY_INFO as usize];
        if result == SUCCESS {
            info[0] = size;
            info[1..5].copy_from_slice(&ty.to_ne_bytes());
            info[5] = attr;
        }
        self.buffer[..KEY_INFO as usize].copy_from_slice(&info);
    }

    /// setInterrupt()
    pub fn interrupt(&mut self) {
        self.status = STATUS_READY;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn read_value() {
        let mut p = Pmio::default();
        p.write_command(CMD_READ_VALUE);
        assert_eq!(p.status, STATUS_READY | STATUS_BUSY | STATUS_GOT_COMMAND);
        let key = u32::from_ne_bytes(*b"#KEY");
        for (i, b) in key.to_ne_bytes().iter().enumerate() {
            assert_eq!(p.write_data(*b), REQ_NONE, "byte {i}");
        }
        assert_eq!(p.write_data(2), REQ_READ_VALUE);
        assert_eq!((p.key, p.size), (key, 2));
        p.complete_read(SUCCESS, &[0xab, 0xcd]);
        assert_eq!(p.read_data(), 0xab);
        assert_eq!(p.read_data(), 0xcd);
        assert_eq!(p.status, STATUS_READY);
        assert_eq!(p.read_data(), 0);
        assert_eq!(p.result, SPURIOUS_DATA);
    }

    #[test]
    fn sizes() {
        // a declared size above the buffer: zeros, at most the buffer
        let mut p = Pmio::default();
        p.write_command(CMD_READ_VALUE);
        for b in [1, 2, 3, 4, 255] {
            p.write_data(b);
        }
        p.complete_read(SUCCESS, &[1, 2]);
        assert_eq!((p.result, p.data_size), (KEY_SIZE_MISMATCH, MAX_DATA as u8));
        // writes stop at the buffer's end
        let mut p = Pmio::default();
        p.write_command(CMD_WRITE_VALUE);
        for b in [1, 2, 3, 4, 200] {
            p.write_data(b);
        }
        for _ in 0..MAX_DATA {
            assert_eq!(p.write_data(7), REQ_NONE);
        }
        assert_eq!(p.write_data(7), REQ_NONE);
        assert_eq!(p.result, SPURIOUS_DATA);
    }
}
