use std::ffi::c_void;
use std::mem::size_of;

use super::AttachError;

type Handle = *mut c_void;

const INVALID_HANDLE: Handle = usize::MAX as Handle;
const PROCESS_ACCESS: u32 = 0x0008 | 0x0010 | 0x0020 | 0x1000;
const PROCESS_QUERY: u32 = 0x1000;
const SNAPSHOT_PROCESSES: u32 = 0x2;
const SNAPSHOT_MODULES: u32 = 0x8 | 0x10;
const ACCESS_DENIED: i32 = 5;

#[repr(C)]
struct ProcessEntry {
    size: u32,
    usage: u32,
    id: u32,
    heap: usize,
    module: u32,
    threads: u32,
    parent: u32,
    priority: i32,
    flags: u32,
    name: [u16; 260],
}

#[repr(C)]
struct ModuleEntry {
    size: u32,
    module_id: u32,
    process_id: u32,
    global_usage: u32,
    process_usage: u32,
    base: *mut u8,
    length: u32,
    handle: Handle,
    name: [u16; 256],
    path: [u16; 260],
}

#[repr(C)]
#[derive(Default)]
struct MemoryCounters {
    size: u32,
    faults: u32,
    peak_working_set: usize,
    working_set: usize,
    quotas: [usize; 6],
}

#[link(name = "kernel32")]
extern "system" {
    fn OpenProcess(access: u32, inherit: i32, id: u32) -> Handle;
    fn CloseHandle(handle: Handle) -> i32;
    fn ReadProcessMemory(process: Handle, address: *const c_void, buffer: *mut c_void, size: usize, read: *mut usize) -> i32;
    fn WriteProcessMemory(process: Handle, address: *mut c_void, buffer: *const c_void, size: usize, written: *mut usize) -> i32;
    fn CreateToolhelp32Snapshot(flags: u32, id: u32) -> Handle;
    fn Process32FirstW(snapshot: Handle, entry: *mut ProcessEntry) -> i32;
    fn Process32NextW(snapshot: Handle, entry: *mut ProcessEntry) -> i32;
    fn Module32FirstW(snapshot: Handle, entry: *mut ModuleEntry) -> i32;
    fn Module32NextW(snapshot: Handle, entry: *mut ModuleEntry) -> i32;
    fn K32GetProcessMemoryInfo(process: Handle, counters: *mut MemoryCounters, size: u32) -> i32;
}

pub struct Process {
    handle: Handle,
    id: u32,
}

unsafe impl Send for Process {}
unsafe impl Sync for Process {}

impl Drop for Process {
    fn drop(&mut self) {
        unsafe { CloseHandle(self.handle) };
    }
}

fn text(characters: &[u16]) -> String {
    let length = characters.iter().position(|character| *character == 0).unwrap_or(characters.len());

    String::from_utf16_lossy(&characters[..length])
}

fn entries<Entry: Copy>(flags: u32, id: u32, mut entry: Entry, first: unsafe extern "system" fn(Handle, *mut Entry) -> i32, next: unsafe extern "system" fn(Handle, *mut Entry) -> i32) -> Vec<Entry> {
    let snapshot = unsafe { CreateToolhelp32Snapshot(flags, id) };

    if snapshot == INVALID_HANDLE {
        return Vec::new();
    }

    let mut entries = Vec::new();
    let mut found = unsafe { first(snapshot, &mut entry) };

    while found != 0 {
        entries.push(entry);
        found = unsafe { next(snapshot, &mut entry) };
    }

    unsafe { CloseHandle(snapshot) };
    entries
}

impl Clone for ProcessEntry {
    fn clone(&self) -> Self {
        *self
    }
}

impl Copy for ProcessEntry {}

impl Clone for ModuleEntry {
    fn clone(&self) -> Self {
        *self
    }
}

impl Copy for ModuleEntry {}

fn modules(id: u32) -> Vec<ModuleEntry> {
    let entry = ModuleEntry { size: size_of::<ModuleEntry>() as u32, ..unsafe { std::mem::zeroed() } };

    entries(SNAPSHOT_MODULES, id, entry, Module32FirstW, Module32NextW)
}

fn working_set(id: u32) -> usize {
    let handle = unsafe { OpenProcess(PROCESS_QUERY, 0, id) };

    if handle.is_null() {
        return 0;
    }

    let process = Process { handle, id };
    let mut counters = MemoryCounters::default();
    let size = size_of::<MemoryCounters>() as u32;

    counters.size = size;

    if unsafe { K32GetProcessMemoryInfo(process.handle, &mut counters, size) } == 0 {
        return 0;
    }

    counters.working_set
}

pub fn find_process(name: &str) -> Option<u32> {
    let wanted = name.to_lowercase();
    let entry = ProcessEntry { size: size_of::<ProcessEntry>() as u32, ..unsafe { std::mem::zeroed() } };

    entries(SNAPSHOT_PROCESSES, 0, entry, Process32FirstW, Process32NextW)
        .iter()
        .filter(|entry| entry.id != 0 && entry.id != std::process::id())
        .filter(|entry| {
            let candidate = text(&entry.name).to_lowercase();
            candidate == wanted || candidate == format!("{wanted}.exe")
        })
        .map(|entry| entry.id)
        .max_by_key(|id| working_set(*id))
}

pub fn open(id: u32) -> Result<(Process, String, u64), AttachError> {
    let handle = unsafe { OpenProcess(PROCESS_ACCESS, 0, id) };

    if handle.is_null() {
        let is_denied = std::io::Error::last_os_error().raw_os_error() == Some(ACCESS_DENIED);

        return Err(if is_denied { AttachError::AccessDenied } else { AttachError::NotFound });
    }

    let process = Process { handle, id };
    let modules = modules(id);
    let main = modules.first().ok_or(AttachError::NoMainModule)?;

    Ok((process, text(&main.name), main.base as u64))
}

pub fn find_module(process: &Process, name: &str) -> Option<u64> {
    modules(process.id).iter().find(|module| text(&module.name).eq_ignore_ascii_case(name)).map(|module| module.base as u64)
}

pub fn read(process: &Process, address: u64, buffer: &mut [u8]) -> bool {
    let mut done = 0;

    unsafe { ReadProcessMemory(process.handle, address as *const c_void, buffer.as_mut_ptr() as *mut c_void, buffer.len(), &mut done) != 0 && done == buffer.len() }
}

pub fn write(process: &Process, address: u64, bytes: &[u8]) -> bool {
    let mut done = 0;

    unsafe { WriteProcessMemory(process.handle, address as *mut c_void, bytes.as_ptr() as *const c_void, bytes.len(), &mut done) != 0 && done == bytes.len() }
}
