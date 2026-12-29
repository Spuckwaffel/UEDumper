use std::ffi::c_void;
use std::fs;
use std::io::ErrorKind;
use std::path::PathBuf;

use super::AttachError;

const COMM_LENGTH: usize = 15;

#[repr(C)]
struct IoVector {
    base: *mut c_void,
    length: usize,
}

extern "C" {
    fn process_vm_readv(process: i32, local: *const IoVector, local_count: u64, remote: *const IoVector, remote_count: u64, flags: u64) -> isize;
    fn process_vm_writev(process: i32, local: *const IoVector, local_count: u64, remote: *const IoVector, remote_count: u64, flags: u64) -> isize;
}

pub struct Process {
    id: u32,
}

struct Mapping {
    start: u64,
    file_offset: u64,
    path: String,
}

fn proc_path(id: u32, entry: &str) -> PathBuf {
    PathBuf::from(format!("/proc/{id}/{entry}"))
}

fn base_name(path: &str) -> &str {
    path.rsplit(['/', '\\']).next().unwrap_or(path)
}

fn argument_zero(id: u32) -> String {
    let bytes = fs::read(proc_path(id, "cmdline")).unwrap_or_default();

    String::from_utf8_lossy(bytes.split(|byte| *byte == 0).next().unwrap_or_default()).into_owned()
}

fn comm(id: u32) -> String {
    fs::read_to_string(proc_path(id, "comm")).unwrap_or_default().trim_end_matches('\n').to_owned()
}

fn executable_path(id: u32) -> String {
    fs::read_link(proc_path(id, "exe")).map(|path| path.to_string_lossy().into_owned()).unwrap_or_default()
}

fn process_name(id: u32) -> String {
    let short_name = comm(id).to_ascii_lowercase();

    for path in [executable_path(id), argument_zero(id)] {
        let name = base_name(&path);

        if !name.is_empty() && name.to_ascii_lowercase().starts_with(&short_name) {
            return name.to_owned();
        }
    }

    let argument = argument_zero(id);
    let name = base_name(&argument);

    if name.to_ascii_lowercase().ends_with(".exe") {
        return name.to_owned();
    }

    comm(id)
}

fn name_matches(candidate: &str, wanted: &str) -> bool {
    let candidate = candidate.to_ascii_lowercase();
    let wanted = wanted.to_ascii_lowercase();

    !candidate.is_empty() && candidate.strip_suffix(".exe").unwrap_or(&candidate) == wanted.strip_suffix(".exe").unwrap_or(&wanted)
}

fn process_matches(id: u32, wanted: &str) -> bool {
    if name_matches(base_name(&argument_zero(id)), wanted) || name_matches(base_name(&executable_path(id)), wanted) {
        return true;
    }

    let short_name = comm(id).to_ascii_lowercase();

    short_name.len() >= COMM_LENGTH && wanted.to_ascii_lowercase().starts_with(&short_name)
}

fn resident_pages(id: u32) -> u64 {
    fs::read_to_string(proc_path(id, "statm")).ok().and_then(|text| text.split_whitespace().nth(1)?.parse().ok()).unwrap_or(0)
}

pub fn find_process(name: &str) -> Option<u32> {
    fs::read_dir("/proc")
        .ok()?
        .flatten()
        .filter_map(|entry| entry.file_name().to_str()?.parse::<u32>().ok())
        .filter(|id| *id != std::process::id() && process_matches(*id, name))
        .max_by_key(|id| resident_pages(*id))
}

fn parse_mapping(line: &str) -> Option<Mapping> {
    let mut rest = line;

    let mut next = || {
        let text = rest.trim_start();
        let end = text.find(' ').unwrap_or(text.len());
        let (word, remaining) = text.split_at(end);
        rest = remaining;
        word
    };

    let (range, _, offset, _, _) = (next(), next(), next(), next(), next());
    let path = rest.trim();

    if path.is_empty() || path.starts_with('[') {
        return None;
    }

    Some(Mapping { start: u64::from_str_radix(range.split('-').next()?, 16).ok()?, file_offset: u64::from_str_radix(offset, 16).ok()?, path: path.to_owned() })
}

fn mappings(id: u32) -> Result<Vec<Mapping>, AttachError> {
    match fs::read_to_string(proc_path(id, "maps")) {
        Ok(text) => Ok(text.lines().filter_map(parse_mapping).collect()),
        Err(error) if error.kind() == ErrorKind::PermissionDenied => Err(AttachError::AccessDenied),
        Err(_) => Err(AttachError::NotFound),
    }
}

pub fn read(process: &Process, address: u64, buffer: &mut [u8]) -> bool {
    let local = IoVector { base: buffer.as_mut_ptr() as *mut c_void, length: buffer.len() };
    let remote = IoVector { base: address as *mut c_void, length: buffer.len() };

    unsafe { process_vm_readv(process.id as i32, &local, 1, &remote, 1, 0) == buffer.len() as isize }
}

pub fn write(process: &Process, address: u64, bytes: &[u8]) -> bool {
    let local = IoVector { base: bytes.as_ptr() as *mut c_void, length: bytes.len() };
    let remote = IoVector { base: address as *mut c_void, length: bytes.len() };

    if unsafe { process_vm_writev(process.id as i32, &local, 1, &remote, 1, 0) } == bytes.len() as isize {
        return true;
    }

    use std::os::unix::fs::FileExt;

    fs::OpenOptions::new().write(true).open(proc_path(process.id, "mem")).is_ok_and(|file| file.write_all_at(bytes, address).is_ok())
}

fn number<const N: usize>(process: &Process, address: u64) -> Option<u64> {
    let mut bytes = [0u8; 8];

    read(process, address, &mut bytes[..N]).then(|| u64::from_le_bytes(bytes))
}

fn has_image_header(process: &Process, address: u64) -> bool {
    number::<4>(process, address).is_some_and(|signature| signature & 0xFFFF == 0x5A4D || signature == 0x464C457F)
}

fn elf_image_size(process: &Process, address: u64) -> Option<u64> {
    const LOAD_SEGMENT: u64 = 1;
    const HEADER_SIZE: u64 = 56;

    if number::<4>(process, address)? != 0x464C457F || number::<1>(process, address + 4)? != 2 {
        return None;
    }

    let segments = address + number::<8>(process, address + 32)?;
    let count = number::<2>(process, address + 56)?;
    let mut size = 0;

    for index in 0..count {
        let segment = segments + index * HEADER_SIZE;

        if number::<4>(process, segment)? == LOAD_SEGMENT {
            size = size.max(number::<8>(process, segment + 16)? + number::<8>(process, segment + 40)?);
        }
    }

    Some(size)
}

fn is_file_view(process: &Process, mappings: &[Mapping], view: &Mapping) -> bool {
    elf_image_size(process, view.start).is_some_and(|size| size != 0 && !mappings.iter().any(|mapping| mapping.path == view.path && mapping.start > view.start && mapping.start < view.start + size))
}

fn is_wine_executable(process: &Process, mapping: &Mapping) -> bool {
    const PE_SIGNATURE: u64 = 0x4550;
    const DLL_FLAG: u64 = 0x2000;
    const PE32_PLUS: u64 = 0x20B;

    if !mapping.path.starts_with("/memfd:") || mapping.file_offset != 0 || number::<2>(process, mapping.start) != Some(0x5A4D) {
        return false;
    }

    let Some(header) = number::<4>(process, mapping.start + 0x3C).map(|offset| mapping.start + offset) else {
        return false;
    };

    number::<4>(process, header) == Some(PE_SIGNATURE)
        && number::<2>(process, header + 24) == Some(PE32_PLUS)
        && number::<2>(process, header + 22).is_some_and(|flags| flags & DLL_FLAG == 0)
        && number::<8>(process, header + 48) == Some(mapping.start)
}

fn lowest_image(process: &Process, mappings: &[Mapping], matches: impl Fn(&Mapping) -> bool) -> Option<u64> {
    let images = || mappings.iter().filter(|mapping| mapping.file_offset == 0 && matches(mapping) && has_image_header(process, mapping.start));

    images().filter(|image| !is_file_view(process, mappings, image)).map(|image| image.start).min().or_else(|| images().map(|image| image.start).min())
}

pub fn open(id: u32) -> Result<(Process, String, u64), AttachError> {
    let mappings = mappings(id)?;
    let process = Process { id };
    let first = mappings.first().ok_or(AttachError::AccessDenied)?;

    if !read(&process, first.start, &mut [0u8]) && std::io::Error::last_os_error().kind() == ErrorKind::PermissionDenied {
        return Err(AttachError::AccessDenied);
    }

    let name = process_name(id);
    let executable = executable_path(id);

    let base = lowest_image(&process, &mappings, |mapping| is_wine_executable(&process, mapping))
        .or_else(|| lowest_image(&process, &mappings, |mapping| name_matches(base_name(&mapping.path), &name)))
        .or_else(|| lowest_image(&process, &mappings, |mapping| mapping.path == executable))
        .ok_or(AttachError::NoMainModule)?;

    Ok((process, name, base))
}

pub fn find_module(process: &Process, name: &str) -> Option<u64> {
    let mut mappings = mappings(process.id).ok()?;
    mappings.retain(|mapping| base_name(&mapping.path).eq_ignore_ascii_case(name));
    mappings.sort_by_key(|mapping| mapping.start);

    let first = mappings.first()?.start;

    if mappings.iter().filter(|mapping| mapping.file_offset == 0).count() < 2 {
        return Some(first);
    }

    let loaded = mappings.windows(2).find(|pair| pair[0].file_offset == 0 && elf_image_size(process, pair[0].start).is_some_and(|size| pair[1].start < pair[0].start + size));

    Some(loaded.map_or(first, |pair| pair[0].start))
}
