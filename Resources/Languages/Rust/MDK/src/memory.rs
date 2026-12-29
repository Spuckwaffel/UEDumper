//! Finds the game, attaches to it and reads and writes its memory.

use std::sync::RwLock;

#[cfg(target_os = "linux")]
#[path = "memory/linux.rs"]
mod platform;

#[cfg(windows)]
#[path = "memory/windows.rs"]
mod platform;

const PAGE_SIZE: u64 = 0x1000;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AttachError {
    NotFound,
    AccessDenied,
    NoMainModule,
}

impl core::fmt::Display for AttachError {
    fn fmt(&self, formatter: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        formatter.write_str(match self {
            Self::NotFound => "the process was not found",
            Self::AccessDenied => "access was denied (run as administrator or root, or allow ptrace)",
            Self::NoMainModule => "the main module of the process was not found",
        })
    }
}

impl std::error::Error for AttachError {}

struct Target {
    process: platform::Process,
    id: u32,
    name: String,
    base: u64,
    modules: Vec<(String, u64)>,
}

static TARGET: RwLock<Option<Target>> = RwLock::new(None);

/// Attaches to a process by name or PID. With several of the same name, the largest one is used.
pub fn attach(name_or_id: &str) -> Result<(), AttachError> {
    detach();

    let id = match name_or_id.parse::<u32>() {
        Ok(id) => id,
        Err(_) => platform::find_process(name_or_id).ok_or(AttachError::NotFound)?,
    };

    let (process, name, base) = platform::open(id)?;
    *TARGET.write().unwrap() = Some(Target { process, id, name, base, modules: Vec::new() });

    Ok(())
}

pub fn detach() {
    *TARGET.write().unwrap() = None;
}

pub fn is_attached() -> bool {
    TARGET.read().unwrap().is_some()
}

pub fn process_id() -> u32 {
    TARGET.read().unwrap().as_ref().map_or(0, |target| target.id)
}

pub fn process_name() -> String {
    TARGET.read().unwrap().as_ref().map_or_else(String::new, |target| target.name.clone())
}

/// Address of a loaded module. An empty name is the main module.
pub fn module_base(name: &str) -> Option<u64> {
    {
        let target = TARGET.read().unwrap();
        let target = target.as_ref()?;

        if name.is_empty() {
            return Some(target.base);
        }

        if let Some((_, base)) = target.modules.iter().find(|(known, _)| known.eq_ignore_ascii_case(name)) {
            return Some(*base);
        }
    }

    let mut target = TARGET.write().unwrap();
    let target = target.as_mut()?;
    let base = platform::find_module(&target.process, name)?;

    target.modules.push((name.to_owned(), base));
    Some(base)
}

/// Fills the buffer from the game. Pages that can't be read become zeros, and the result is false then.
pub fn read_bytes(address: u64, buffer: &mut [u8]) -> bool {
    let target = TARGET.read().unwrap();

    let Some(target) = target.as_ref() else {
        buffer.fill(0);
        return false;
    };

    if platform::read(&target.process, address, buffer) {
        return true;
    }

    let mut is_complete = true;
    let mut done = 0;

    while done < buffer.len() {
        let current = address.wrapping_add(done as u64);
        let length = (buffer.len() - done).min((PAGE_SIZE - current % PAGE_SIZE) as usize);
        let chunk = &mut buffer[done..done + length];

        if !platform::read(&target.process, current, chunk) {
            chunk.fill(0);
            is_complete = false;
        }

        done += length;
    }

    is_complete
}

pub fn write_bytes(address: u64, bytes: &[u8]) -> bool {
    TARGET.read().unwrap().as_ref().is_some_and(|target| platform::write(&target.process, address, bytes))
}
