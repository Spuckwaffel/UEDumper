//! Reads the engine's object array and name table.

use std::cell::RefCell;
use std::collections::HashMap;

use crate::layout::*;
use crate::types::name_part;
use crate::{decryption, memory, FName, Ptr, HookFunction, RawAddress, TWeakObjectPtr, UnrealType};

const MAXIMUM_NAME_LENGTH: usize = 4095;
const LEGACY_NAME_LENGTH: usize = 1024;
const LEGACY_ELEMENTS_PER_CHUNK: u32 = 0x4000;
const MAXIMUM_DEPTH: usize = 256;

fn read<T: UnrealType>(address: u64) -> T {
    T::read(address).unwrap_or_else(T::zeroed)
}

#[allow(clippy::unnecessary_cast)]
fn read_pointer(address: u64) -> u64 {
    read::<RawAddress>(address) as u64
}

fn read_encrypted(address: u64, decrypt: HookFunction) -> u64 {
    decrypt(read_pointer(address), address)
}

fn offset_address(address: u64, offset: i32) -> u64 {
    address.wrapping_add(offset as i64 as u64)
}

fn is_default_object(name: &str) -> bool {
    name.get(..9).is_some_and(|start| start.eq_ignore_ascii_case("Default__"))
}

pub struct Runtime {
    object_array: u64,
    objects: u64,
    name_pool: u64,
    names: RefCell<HashMap<u32, String>>,
}

impl Runtime {
    /// None when nothing is attached, or GObjects or GNames can't be read.
    pub fn new() -> Option<Self> {
        if G_OBJECTS_RVA == 0 || G_NAMES_RVA == 0 {
            return None;
        }

        let object_array = memory::module_base(G_OBJECTS_MODULE)? + G_OBJECTS_RVA;
        let name_pool = memory::module_base(G_NAMES_MODULE)? + G_NAMES_RVA;

        decryption::Initialize();

        let object_array = decryption::GObjectsAddress(object_array, object_array);
        let name_pool = decryption::GNamesAddress(name_pool, name_pool);
        let list = offset_address(object_array, OBJECTS_OFFSET);
        let objects = if OBJECTS_INLINE_CHUNKS { list } else { decryption::GObjectsObjects(read_pointer(list) ^ POINTER_XOR_KEY, list) };

        let runtime = Self { object_array, objects, name_pool, names: RefCell::new(HashMap::new()) };

        (objects != 0 && runtime.object_count() > 0).then_some(runtime)
    }

    pub fn object_count(&self) -> usize {
        let address = offset_address(self.object_array, NUM_ELEMENTS_OFFSET);
        let count = decryption::GObjectsNumElements(read::<u32>(address) as u64, address);

        usize::try_from(count as i32).unwrap_or(0)
    }

    fn chunk(&self, index: usize) -> u64 {
        read_encrypted(self.objects + (index * POINTER_SIZE as usize) as u64, decryption::GObjectsChunk)
    }

    fn decode_item(item: &[u8]) -> u64 {
        if OBJECTS_PACKED_ITEMS {
            let flags = u64::from_bytes(item);
            let low = u32::from_bytes(&item[8..]) as u64;

            return ((flags >> 32) & 0x1FFF) << 35 | low << 3;
        }

        #[allow(clippy::unnecessary_cast)]
        {
            RawAddress::from_bytes(&item[OBJECT_POINTER_OFFSET as usize..]) as u64
        }
    }

    /// The object at an index of GObjects. Null for free slots.
    pub fn object_at(&self, index: usize) -> Ptr<u8> {
        if index >= self.object_count() {
            return Ptr::null();
        }

        self.item_object(index)
    }

    fn default_item(&self, index: usize) -> u64 {
        let stride = ITEM_STRIDE as usize;
        let per_chunk = ELEMENTS_PER_CHUNK as usize;

        if !OBJECTS_CHUNKED {
            return self.objects + (index * stride) as u64;
        }

        match self.chunk(index / per_chunk) {
            0 => 0,
            chunk => chunk + CHUNK_PADDING + (index % per_chunk * stride) as u64,
        }
    }

    fn item_object(&self, index: usize) -> Ptr<u8> {
        let item = decryption::GObjectsItemAddress(self.default_item(index), index as u64);

        if item == 0 {
            return Ptr::null();
        }

        let mut bytes = vec![0u8; ITEM_STRIDE as usize];
        memory::read_bytes(item, &mut bytes);

        Ptr::new(decryption::GObjectsItem(Self::decode_item(&bytes), item))
    }

    /// Every object that exists, read in large blocks.
    pub fn objects(&self) -> Vec<Ptr<u8>> {
        let count = self.object_count();

        if decryption::HAS_ITEM_ADDRESS_HOOK {
            return (0..count).map(|index| self.item_object(index)).filter(|object| !object.is_null()).collect();
        }

        let stride = ITEM_STRIDE as usize;
        let per_chunk = if OBJECTS_CHUNKED { ELEMENTS_PER_CHUNK as usize } else { count.max(1) };
        let mut objects = Vec::with_capacity(count);

        for first in (0..count).step_by(per_chunk) {
            let start = if OBJECTS_CHUNKED { self.chunk(first / per_chunk) } else { self.objects };

            if start == 0 {
                continue;
            }

            let padding = if OBJECTS_CHUNKED { CHUNK_PADDING } else { 0 };
            let mut bytes = vec![0u8; per_chunk.min(count - first) * stride];
            memory::read_bytes(start + padding, &mut bytes);

            let addresses = (start + padding..).step_by(stride);
            let decrypted = bytes.chunks_exact(stride).zip(addresses).map(|(item, address)| decryption::GObjectsItem(Self::decode_item(item), address));

            objects.extend(decrypted.filter(|address| *address != 0).map(Ptr::new));
        }

        objects
    }

    fn name_text(bytes: &[u8], is_wide: bool, stops_at_zero: bool) -> String {
        let end = |length: Option<usize>, full: usize| if stops_at_zero { length.unwrap_or(full) } else { full };

        if !is_wide {
            let length = end(bytes.iter().position(|byte| *byte == 0), bytes.len());

            return String::from_utf8_lossy(&bytes[..length]).into_owned();
        }

        let characters: Vec<u16> = bytes.chunks_exact(2).map(u16::from_bytes).collect();
        let length = end(characters.iter().position(|character| *character == 0), characters.len());

        String::from_utf16_lossy(&characters[..length])
    }

    fn decrypt_name(mut bytes: Vec<u8>, is_wide: bool, index: u32) -> Vec<u8> {
        if decryption::HAS_CHARACTER_HOOK {
            let size = if is_wide { 2 } else { 1 };
            let length = (bytes.len() / size) as u64;

            for (position, character) in bytes.chunks_exact_mut(size).enumerate() {
                let decrypted = decryption::FNameCharacter(u64::from_bytes(character), position as u64, length, is_wide).to_le_bytes();
                character.copy_from_slice(&decrypted[..size]);
            }
        }

        decryption::FNameEntry(bytes, index as u64)
    }

    fn read_pool_entry(&self, index: u32) -> String {
        let block_address = offset_address(self.name_pool, BLOCKS_OFFSET) + (POINTER_SIZE as u64) * (index >> BLOCK_BITS) as u64;
        let block = read_encrypted(block_address, decryption::GNamesBlock);
        let slot = (index & ((1 << BLOCK_BITS) - 1)) as u64;
        let default_entry = if block == 0 { 0 } else { offset_address(block + slot * ENTRY_STRIDE as u64, ENTRY_HEADER_OFFSET) };
        let entry = decryption::GNamesEntryAddress(default_entry, index as u64);

        if entry == 0 {
            return String::new();
        }

        let header = decryption::FNameHeader(read::<u16>(entry) as u64, entry) as u16;
        let is_wide = header & 1 != 0;
        let length = (header >> LENGTH_SHIFT) as usize;

        if length > MAXIMUM_NAME_LENGTH {
            return String::new();
        }

        let mut bytes = vec![0u8; length * if is_wide { 2 } else { 1 }];
        memory::read_bytes(entry + 2, &mut bytes);

        Self::name_text(&Self::decrypt_name(bytes, is_wide, index), is_wide, false)
    }

    fn read_legacy_entry(&self, index: u32) -> String {
        let array = offset_address(self.name_pool, LEGACY_CHUNKS_OFFSET);
        let read_block = |address: u64| read_encrypted(address, decryption::GNamesBlock);

        let default_entry = if NAME_POOL_KIND == "legacy-offsets" {
            self.offset_pool_entry(array, index)
        } else {
            let (entries, slot) = if NAME_POOL_KIND == "legacy-flat" {
                (read_block(array), index)
            } else {
                let table = if NAME_POOL_KIND == "legacy-chunk-table" { read_block(array) } else { array };
                let chunk = (index / LEGACY_ELEMENTS_PER_CHUNK) as u64;

                (if table == 0 { 0 } else { read_block(table + POINTER_SIZE as u64 * chunk) }, index % LEGACY_ELEMENTS_PER_CHUNK)
            };

            if entries == 0 { 0 } else { read_encrypted(entries + POINTER_SIZE as u64 * slot as u64, decryption::GNamesEntry) }
        };
        let entry = decryption::GNamesEntryAddress(default_entry, index as u64);

        if entry == 0 {
            return String::new();
        }

        let mut bytes = vec![0u8; LEGACY_NAME_LENGTH];
        memory::read_bytes(offset_address(entry, LEGACY_NAME_OFFSET), &mut bytes);

        Self::name_text(&Self::decrypt_name(bytes, false, index), false, true)
    }

    fn offset_pool_entry(&self, pool_pointer_address: u64, index: u32) -> u64 {
        let pool_base = read_encrypted(pool_pointer_address, decryption::GNamesBlock);
        let pool_size = read::<u32>(pool_pointer_address + POINTER_SIZE as u64);
        let hardcoded_names = LEGACY_HARDCODED_NAMES.max(0) as u32;

        let offset = if index < hardcoded_names {
            let hardcoded_offsets = self.name_pool - 4 * hardcoded_names as u64;

            read::<u32>(hardcoded_offsets + 4 * index as u64)
        } else {
            index
        };

        if pool_base == 0 || offset == 0 || offset % 4 != 0 || offset > pool_size {
            return 0;
        }

        pool_base + offset as u64
    }

    /// The text of a name table entry.
    pub fn resolve_name(&self, index: u32) -> String {
        if let Some(name) = self.names.borrow().get(&index) {
            return name.clone();
        }

        let resolved = if decryption::HAS_RESOLVE_HOOK { String::from_utf8_lossy(&decryption::GNamesResolve(index as u64)).into_owned() } else { String::new() };
        let name = if !resolved.is_empty() {
            resolved
        } else if NAME_POOL_KIND == "pool" {
            self.read_pool_entry(index)
        } else {
            self.read_legacy_entry(index)
        };
        self.names.borrow_mut().insert(index, name.clone());

        name
    }

    pub fn name(&self, name: FName) -> String {
        self.name_text_of(&name.decrypted_bytes(0, decryption::DECRYPTS_NAMES_LATE.then_some(decryption::FNameRecord as HookFunction)))
    }

    fn name_text_of(&self, bytes: &[u8]) -> String {
        let uses_display_index = NAME_POOL_KIND != "pool" && CASE_PRESERVING_NAME && NAME_DISPLAY_INDEX_OFFSET >= 0;
        let text = self.resolve_name(name_part(bytes, if uses_display_index { NAME_DISPLAY_INDEX_OFFSET } else { NAME_COMPARISON_INDEX_OFFSET }));

        match name_part(bytes, NAME_NUMBER_OFFSET) as i32 {
            number if number > 0 => format!("{text}_{}", number - 1),
            _ => text,
        }
    }

    pub fn class_of<T>(&self, object: Ptr<T>) -> Ptr<u8> {
        self.pointer_in(object, OBJECT_CLASS_OFFSET, decryption::UObjectClassPrivate)
    }

    pub fn outer_of<T>(&self, object: Ptr<T>) -> Ptr<u8> {
        self.pointer_in(object, OBJECT_OUTER_OFFSET, decryption::UObjectOuterPrivate)
    }

    pub fn super_of<T>(&self, structure: Ptr<T>) -> Ptr<u8> {
        self.pointer_in(structure, STRUCT_SUPER_OFFSET, decryption::UStructSuperStruct)
    }

    fn pointer_in<T>(&self, object: Ptr<T>, offset: i32, decrypt: HookFunction) -> Ptr<u8> {
        if object.is_null() {
            return Ptr::null();
        }

        Ptr::new(read_encrypted(offset_address(object.address(), offset), decrypt))
    }

    pub fn name_of<T>(&self, object: Ptr<T>) -> String {
        if object.is_null() {
            return "None".to_owned();
        }

        let address = offset_address(object.address(), OBJECT_NAME_OFFSET);
        let name = FName::read_raw(address).unwrap_or_else(FName::zeroed);

        self.name_text_of(&name.decrypted_bytes(address, Some(decryption::UObjectNamePrivate)))
    }

    /// The path of an object, such as `/Script/Engine.Actor`.
    pub fn path_of<T>(&self, object: Ptr<T>) -> String {
        let mut names = vec![self.name_of(object)];
        let mut outer = self.outer_of(object);

        while !outer.is_null() && names.len() <= MAXIMUM_DEPTH {
            names.push(self.name_of(outer));
            outer = self.outer_of(outer);
        }

        names.reverse();
        names.join(".")
    }

    /// The class and path of an object, such as `World /Game/Maps/Entry.Entry`.
    pub fn full_name_of<T>(&self, object: Ptr<T>) -> String {
        if object.is_null() {
            return "None".to_owned();
        }

        format!("{} {}", self.name_of(self.class_of(object)), self.path_of(object))
    }

    /// Whether an object is of a class, given by its engine name (`Actor` for `AActor`), or of a class derived from it.
    pub fn is_a<T>(&self, object: Ptr<T>, class_name: &str) -> bool {
        let mut class = self.class_of(object);

        for _ in 0..MAXIMUM_DEPTH {
            if class.is_null() {
                return false;
            }

            if self.name_of(class).eq_ignore_ascii_case(class_name) {
                return true;
            }

            class = self.super_of(class);
        }

        false
    }

    /// The object as another class, or None if it isn't one.
    pub fn downcast<T: UnrealType, U>(&self, object: Ptr<U>) -> Option<Ptr<T>> {
        self.is_a(object, class_name::<T>()).then(|| object.cast())
    }

    pub fn find_object(&self, path: &str) -> Option<Ptr<u8>> {
        let name = path.rsplit('.').next().unwrap_or(path);

        self.objects().into_iter().find(|object| self.name_of(*object).eq_ignore_ascii_case(name) && self.path_of(*object).eq_ignore_ascii_case(path))
    }

    /// Every object of a class, derived classes and class defaults included.
    pub fn find_objects<T: UnrealType>(&self) -> Vec<Ptr<T>> {
        self.objects().into_iter().filter_map(|object| self.downcast(object)).collect()
    }

    pub fn weak_object<T>(&self, pointer: TWeakObjectPtr<T>) -> Ptr<T> {
        usize::try_from(pointer.index).map_or(Ptr::null(), |index| self.object_at(index).cast())
    }

    fn global(module: &str, rva: u64, decrypt: HookFunction) -> Option<u64> {
        if rva == 0 {
            return None;
        }

        Some(read_encrypted(memory::module_base(module)? + rva, decrypt)).filter(|address| *address != 0)
    }

    pub fn find_engine(&self) -> Ptr<u8> {
        if let Some(engine) = Self::global(G_ENGINE_MODULE, G_ENGINE_RVA, decryption::GEngine) {
            return Ptr::new(engine);
        }

        self.objects().into_iter().find(|object| self.is_a(*object, "Engine") && !is_default_object(&self.name_of(*object))).unwrap_or(Ptr::null())
    }

    fn world_from_managers(&self) -> Option<u64> {
        const POINTER_MASK: u64 = 0x0000_FFFF_FFFF_FFFF;

        if WORLD_SIGNIFICANCE_MANAGERS_RVA == 0 {
            return None;
        }

        let map = memory::module_base(WORLD_SIGNIFICANCE_MANAGERS_MODULE)? + WORLD_SIGNIFICANCE_MANAGERS_RVA;
        let elements = read_pointer(map);
        let count = read::<i32>(map + 8).clamp(0, 4096) as u64;
        let secondary_flags = read_pointer(map + 0x20);
        let flags = if secondary_flags != 0 { secondary_flags } else { map + 0x10 };

        if elements == 0 {
            return None;
        }

        [8u64, 16].into_iter().flat_map(|value_offset| (0..count).map(move |index| (value_offset, index))).find_map(|(value_offset, index)| {
            if (read::<u32>(flags + index / 32 * 4) >> (index % 32)) & 1 == 0 {
                return None;
            }

            let manager = read::<u64>(elements + index * (value_offset + 16) + value_offset) & POINTER_MASK;
            let world = self.outer_of(Ptr::<u8>::new(manager));

            self.is_a(world, "World").then(|| world.address())
        })
    }

    /// The world the game is in: from GWorld if it is known, otherwise searched for in the objects.
    pub fn find_world(&self) -> Ptr<u8> {
        if let Some(world) = Self::global(G_WORLD_MODULE, G_WORLD_RVA, decryption::GWorld).or_else(|| self.world_from_managers()) {
            return Ptr::new(world);
        }

        let mut fallback = Ptr::null();

        for world in self.objects() {
            if !self.name_of(self.class_of(world)).eq_ignore_ascii_case("World") || is_default_object(&self.name_of(world)) {
                continue;
            }

            if WORLD_LEVEL_COLLECTIONS_OFFSET < 0 {
                return world;
            }

            let collections = offset_address(world.address(), WORLD_LEVEL_COLLECTIONS_OFFSET);

            if read_pointer(collections) != 0 && (1..=64).contains(&read::<i32>(collections + POINTER_SIZE as u64)) {
                return world;
            }

            if fallback.is_null() {
                fallback = world;
            }
        }

        fallback
    }
}

/// The engine name of a type: `Actor` for `AActor`.
pub fn class_name<T: UnrealType>() -> &'static str {
    T::PATH.rsplit('.').next().unwrap_or(T::PATH)
}
