/// # Safety is on the caller: `address` has to be readable in this process.
pub fn read_bytes(address: u64, buffer: &mut [u8]) -> bool {
    if address == 0 {
        buffer.fill(0);
        return false;
    }

    unsafe { core::ptr::copy_nonoverlapping(address as usize as *const u8, buffer.as_mut_ptr(), buffer.len()) };
    true
}

/// # Safety is on the caller: `address` has to be writable in this process.
pub fn write_bytes(address: u64, bytes: &[u8]) -> bool {
    if address == 0 {
        return false;
    }

    unsafe { core::ptr::copy_nonoverlapping(bytes.as_ptr(), address as usize as *mut u8, bytes.len()) };
    true
}
