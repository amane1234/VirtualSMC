//! cargo +nightly fuzz run pmio: any sequence of port accesses, with a keystore that answers anything, must run
//! without a panic (the kext has no way to report one) and keep the buffer indexes inside the buffer.
#![no_main]
use libfuzzer_sys::fuzz_target;
use vsmc_core::pmio::*;

fuzz_target!(|ops: Vec<(u8, u8, u8)>| {
    let mut p = Pmio::default();
    for (op, a, b) in ops {
        match op % 4 {
            0 => p.write_command(if a & 0x80 != 0 { a } else { 0x10 + a % 5 }),
            1 => match p.write_data(a) {
                REQ_READ_VALUE => {
                    let value = [b; 255];
                    let len = if b & 1 != 0 { p.size as usize } else { (b as usize) % 256 };
                    p.complete_read(if b & 2 != 0 { 0 } else { 132 }, &value[..len]);
                }
                REQ_WRITE_VALUE => p.complete_write(b),
                REQ_KEY_FROM_INDEX => p.complete_key(if b & 1 != 0 { 0 } else { 184 }, b as u32),
                REQ_KEY_INFO => p.complete_key_info(if b & 1 != 0 { 0 } else { 132 }, a, b as u32, a),
                _ => {}
            },
            2 => {
                let _ = p.read_data();
            }
            _ => p.interrupt(),
        }
        assert!(p.data_index <= p.data_size && p.data_size as usize <= MAX_DATA);
    }
});
