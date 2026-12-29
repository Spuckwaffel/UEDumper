use core::marker::PhantomData;
use core::mem::{size_of, MaybeUninit};

use crate::layout;
use crate::memory;
use crate::{RawAddress, NAME_HOOKS};

const MAXIMUM_ELEMENTS: i32 = 0x1000000;
pub(crate) const NAME_BUFFER_SIZE: usize = 16;

pub type HookFunction = fn(u64, u64) -> u64;

/// An encrypted member. It is decrypted right after it is read from the game.
pub struct MemberHook {
    pub offset: usize,
    pub size: usize,
    pub decrypt: HookFunction,
}

/// The encrypted members of a type and of its base.
pub struct Hooks {
    pub members: &'static [MemberHook],
    pub base: Option<&'static Hooks>,
}

impl Hooks {
    /// Decrypts the members inside `bytes`, which were read at `start` of the object.
    fn apply(&self, bytes: &mut [u8], start: usize, object: u64) {
        for member in self.members {
            if member.offset < start || member.offset + member.size > start + bytes.len() {
                continue;
            }

            decrypt_value(&mut bytes[member.offset - start..][..member.size], object + member.offset as u64, member.decrypt);
        }

        if let Some(base) = self.base {
            base.apply(bytes, start, object);
        }
    }
}

fn decrypt_value(bytes: &mut [u8], address: u64, decrypt: HookFunction) {
    let mut value = [0u8; 8];
    value[..bytes.len()].copy_from_slice(bytes);

    let decrypted = decrypt(u64::from_le_bytes(value), address).to_le_bytes();
    bytes.copy_from_slice(&decrypted[..bytes.len()]);
}

fn bytes_of<T: UnrealType>(value: &mut T) -> &mut [u8] {
    unsafe { core::slice::from_raw_parts_mut(value as *mut T as *mut u8, size_of::<T>()) }
}

/// Everything that can be copied out of the game: every bit pattern is a valid value.
pub trait UnrealType: Copy {
    /// Distance between two elements in an array.
    const STRIDE: usize = size_of::<Self>();

    /// Path of the class or struct in the engine, empty for other types.
    const PATH: &'static str = "";

    /// The encrypted members, none for most types.
    const HOOKS: Option<&'static Hooks> = None;

    fn zeroed() -> Self {
        unsafe { MaybeUninit::zeroed().assume_init() }
    }

    /// Reads a value from the game. None when the address is null or can't be read.
    fn read(address: u64) -> Option<Self> {
        Self::read_raw(address).map(|value| value.decrypted_at(address))
    }

    /// Reads a value without decrypting it.
    fn read_raw(address: u64) -> Option<Self> {
        let mut value = Self::zeroed();

        if address == 0 || !memory::read_bytes(address, bytes_of(&mut value)) {
            return None;
        }

        Some(value)
    }

    #[doc(hidden)]
    fn decrypted_at(mut self, address: u64) -> Self {
        if let Some(hooks) = Self::HOOKS {
            hooks.apply(bytes_of(&mut self), 0, address);
        }

        self
    }

    fn from_bytes(bytes: &[u8]) -> Self {
        let mut value = Self::zeroed();
        let length = bytes.len().min(size_of::<Self>());

        unsafe { core::ptr::copy_nonoverlapping(bytes.as_ptr(), &mut value as *mut Self as *mut u8, length) };
        value
    }

    fn write(&self, address: u64) -> bool {
        let bytes = unsafe { core::slice::from_raw_parts(self as *const Self as *const u8, size_of::<Self>()) };

        address != 0 && memory::write_bytes(address, bytes)
    }
}

macro_rules! plain_types {
    ($($name:ty),*) => { $(impl UnrealType for $name {})* };
}

plain_types!(i8, i16, i32, i64, u8, u16, u32, u64, f32, f64);

impl<T: UnrealType, const N: usize> UnrealType for [T; N] {}

macro_rules! unreal_type {
    ($name:ident, $stride:expr, $path:expr) => {
        unreal_type!($name, $stride, $path, None);
    };
    ($name:ident, $stride:expr, $path:expr, $hooks:expr) => {
        impl Clone for $name {
            fn clone(&self) -> Self {
                *self
            }
        }

        impl Copy for $name {}

        impl UnrealType for $name {
            const STRIDE: usize = $stride;
            const PATH: &'static str = $path;
            const HOOKS: Option<&'static Hooks> = $hooks;
        }
    };
}

macro_rules! unreal_base {
    ($name:ident, $base:ident) => {
        impl core::ops::Deref for $name {
            type Target = $base;

            fn deref(&self) -> &$base {
                &self.base
            }
        }

        impl core::ops::DerefMut for $name {
            fn deref_mut(&mut self) -> &mut $base {
                &mut self.base
            }
        }
    };
}

macro_rules! check_size {
    ($name:ident, $size:expr) => {
        const _: () = assert!(core::mem::size_of::<$name>() == $size);
    };
}

macro_rules! check_offsets {
    ($name:ident, { $($member:ident: $offset:expr,)* }) => {
        const _: () = { $(assert!(core::mem::offset_of!($name, $member) == $offset);)* };
    };
}

/// Reads one member without reading the whole object: `read_member!(actor, AActor, RootComponent)`.
#[macro_export]
macro_rules! read_member {
    ($pointer:expr, $type:ty, $member:ident) => {
        $pointer.cast::<$type>().member(core::mem::offset_of!($type, $member), |object: &$type| object.$member)
    };
}

pub(crate) fn read_bit<T>(value: &T, offset: usize, bit: u32) -> bool {
    debug_assert!(offset < size_of::<T>());

    let byte = unsafe { *(value as *const T as *const u8).add(offset) };
    (byte >> bit) & 1 != 0
}

pub(crate) fn read_overlapped<T, F: UnrealType>(value: &T, offset: usize) -> F {
    debug_assert!(offset + size_of::<F>() <= size_of::<T>());

    unsafe { ((value as *const T as *const u8).add(offset) as *const F).read_unaligned() }
}

/// One byte that is true when it isn't zero.
#[repr(transparent)]
#[derive(Clone, Copy)]
pub struct Bool(pub u8);

impl UnrealType for Bool {}

impl Bool {
    pub fn get(&self) -> bool {
        self.0 != 0
    }
}

impl From<Bool> for bool {
    fn from(value: Bool) -> bool {
        value.0 != 0
    }
}

impl core::fmt::Debug for Bool {
    fn fmt(&self, formatter: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        core::fmt::Debug::fmt(&self.get(), formatter)
    }
}

/// A pointer in the game.
#[repr(C, packed)]
pub struct Ptr<T> {
    address: RawAddress,
    target: PhantomData<fn() -> T>,
}

impl<T> Clone for Ptr<T> {
    fn clone(&self) -> Self {
        *self
    }
}

impl<T> Copy for Ptr<T> {}

impl<T> UnrealType for Ptr<T> {}

impl<T> PartialEq for Ptr<T> {
    fn eq(&self, other: &Self) -> bool {
        self.address() == other.address()
    }
}

impl<T> Eq for Ptr<T> {}

impl<T> core::fmt::Debug for Ptr<T> {
    fn fmt(&self, formatter: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        write!(formatter, "0x{:X}", self.address())
    }
}

impl<T> Ptr<T> {
    pub const fn new(address: u64) -> Self {
        Self { address: address as RawAddress, target: PhantomData }
    }

    pub const fn null() -> Self {
        Self::new(0)
    }

    pub fn address(&self) -> u64 {
        #[allow(clippy::unnecessary_cast)]
        {
            self.address as u64
        }
    }

    pub fn is_null(&self) -> bool {
        self.address() == 0
    }

    pub fn cast<U>(&self) -> Ptr<U> {
        Ptr::new(self.address())
    }
}

impl<T: UnrealType> Ptr<T> {
    /// Copies the whole object. None when the pointer is null or can't be read.
    pub fn read(&self) -> Option<T> {
        T::read(self.address())
    }

    #[doc(hidden)]
    pub fn member<F: UnrealType>(&self, offset: usize, _type: impl Fn(&T) -> F) -> Option<F> {
        self.member_at(offset)
    }

    pub(crate) fn member_at<F: UnrealType>(&self, offset: usize) -> Option<F> {
        if self.is_null() {
            return None;
        }

        let mut value = F::read_raw(self.address() + offset as u64)?;

        if let Some(hooks) = T::HOOKS {
            hooks.apply(bytes_of(&mut value), offset, self.address());
        }

        Some(value)
    }
}

/// Reads a struct the decryption script located, and decrypts its numbers one by one.
pub(crate) fn read_located<T: UnrealType>(address: u64, numbers: Option<(usize, HookFunction)>) -> Option<T> {
    let mut value = T::read(address)?;

    if let Some((size, decrypt)) = numbers {
        for (index, number) in bytes_of(&mut value).chunks_exact_mut(size).enumerate() {
            decrypt_value(number, address + (index * size) as u64, decrypt);
        }
    }

    Some(value)
}

/// An array header. The elements are read on demand.
#[repr(C, packed)]
pub struct TArray<T> {
    data: Ptr<T>,
    count: i32,
    capacity: i32,
}

impl<T> Clone for TArray<T> {
    fn clone(&self) -> Self {
        *self
    }
}

impl<T> Copy for TArray<T> {}

impl<T> UnrealType for TArray<T> {}

impl<T> TArray<T> {
    pub fn data(&self) -> u64 {
        self.data.address()
    }

    pub fn is_valid(&self) -> bool {
        let (count, capacity) = (self.count, self.capacity);

        self.data() != 0 && count > 0 && count <= capacity && capacity <= MAXIMUM_ELEMENTS
    }

    pub fn len(&self) -> usize {
        if self.is_valid() {
            self.count as usize
        } else {
            0
        }
    }

    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }
}

impl<T: UnrealType> TArray<T> {
    pub fn element_address(&self, index: usize) -> Option<u64> {
        (index < self.len()).then(|| self.data() + (index * T::STRIDE) as u64)
    }

    pub fn get(&self, index: usize) -> Option<T> {
        T::read(self.element_address(index)?)
    }

    /// Reads up to `count` elements from `first` on in one go.
    pub fn range(&self, first: usize, count: usize) -> Vec<T> {
        let count = count.min(self.len().saturating_sub(first));

        if count == 0 {
            return Vec::new();
        }

        read_elements(self.data() + (first * T::STRIDE) as u64, count, T::STRIDE).into_iter().map(|(address, bytes)| T::from_bytes(&bytes).decrypted_at(address)).collect()
    }

    pub fn to_vec(&self) -> Vec<T> {
        self.range(0, self.len())
    }

    pub fn iter(&self) -> std::vec::IntoIter<T> {
        self.to_vec().into_iter()
    }
}

impl<T: UnrealType> IntoIterator for TArray<T> {
    type Item = T;
    type IntoIter = std::vec::IntoIter<T>;

    fn into_iter(self) -> Self::IntoIter {
        self.iter()
    }
}

fn read_elements(address: u64, count: usize, stride: usize) -> Vec<(u64, Vec<u8>)> {
    let mut bytes = vec![0u8; count * stride];
    memory::read_bytes(address, &mut bytes);

    bytes.chunks_exact(stride).enumerate().map(|(index, chunk)| (address + (index * stride) as u64, chunk.to_vec())).collect()
}

#[repr(C, packed)]
#[derive(Clone, Copy)]
pub struct FString {
    characters: TArray<u16>,
}

impl UnrealType for FString {}

impl FString {
    fn units(&self) -> Vec<u16> {
        let mut units = self.characters.to_vec();
        units.truncate(units.iter().position(|unit| *unit == 0).unwrap_or(units.len()));

        units
    }

    pub(crate) fn decrypted(&self, decrypt: HookFunction) -> String {
        let units: Vec<u16> = self.units().into_iter().zip(0..).map(|(unit, position)| decrypt(unit as u64, position) as u16).collect();

        String::from_utf16_lossy(&units)
    }
}

impl core::fmt::Display for FString {
    fn fmt(&self, formatter: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        formatter.write_str(&String::from_utf16_lossy(&self.units()))
    }
}

/// An index into the name table. In the MDK, `Runtime::name` turns it into text.
#[repr(C, packed)]
#[derive(Clone, Copy, PartialEq, Eq, Hash)]
pub struct FName {
    bytes: [u8; layout::NAME_SIZE as usize],
}

impl UnrealType for FName {
    const HOOKS: Option<&'static Hooks> = NAME_HOOKS;
}

pub(crate) fn name_part(bytes: &[u8], offset: i32) -> u32 {
    match usize::try_from(offset) {
        Ok(offset) if offset + 4 <= bytes.len() => u32::from_le_bytes([bytes[offset], bytes[offset + 1], bytes[offset + 2], bytes[offset + 3]]),
        _ => 0,
    }
}

impl FName {
    /// The bytes of the name, with zeros behind them, and its first 8 bytes decrypted.
    pub(crate) fn decrypted_bytes(&self, address: u64, decrypt: Option<HookFunction>) -> [u8; NAME_BUFFER_SIZE] {
        let mut bytes = [0u8; NAME_BUFFER_SIZE];
        bytes[..self.bytes.len()].copy_from_slice(&self.bytes);

        if let Some(decrypt) = decrypt {
            decrypt_value(&mut bytes[..8], address, decrypt);
        }

        bytes
    }

    fn part(&self, offset: i32) -> u32 {
        name_part(&self.bytes, offset)
    }

    pub fn comparison_index(&self) -> u32 {
        self.part(layout::NAME_COMPARISON_INDEX_OFFSET)
    }

    pub fn number(&self) -> i32 {
        self.part(layout::NAME_NUMBER_OFFSET) as i32
    }

    pub fn display_index(&self) -> u32 {
        if layout::NAME_DISPLAY_INDEX_OFFSET < 0 {
            return self.comparison_index();
        }

        self.part(layout::NAME_DISPLAY_INDEX_OFFSET)
    }
}

#[repr(C, packed)]
pub struct TWeakObjectPtr<T> {
    pub index: i32,
    pub serial_number: i32,
    target: PhantomData<fn() -> T>,
}

impl<T> Clone for TWeakObjectPtr<T> {
    fn clone(&self) -> Self {
        *self
    }
}

impl<T> Copy for TWeakObjectPtr<T> {}

impl<T> UnrealType for TWeakObjectPtr<T> {}

#[repr(C, packed)]
pub struct TScriptInterface<T> {
    pub object: Ptr<T>,
    pub interface: Ptr<u8>,
}

impl<T> Clone for TScriptInterface<T> {
    fn clone(&self) -> Self {
        *self
    }
}

impl<T> Copy for TScriptInterface<T> {}

impl<T> UnrealType for TScriptInterface<T> {}

#[repr(C, packed)]
#[derive(Clone, Copy)]
struct SparseHeader {
    elements: TArray<u8>,
    inline_flags: [u32; 4],
    flags: u64,
    flag_count: i32,
    flag_capacity: i32,
    first_free: i32,
    free_count: i32,
}

impl UnrealType for SparseHeader {}

fn set_elements(bytes: &[u8], stride: usize) -> Vec<(u64, Vec<u8>)> {
    if layout::COMPACT_CONTAINERS {
        let elements = TArray::<u8>::from_bytes(bytes);

        return read_elements(elements.data(), elements.len(), stride);
    }

    let header = SparseHeader::from_bytes(bytes);
    let (elements, free_count, flags) = (header.elements, header.free_count, header.flags);
    let count = elements.len();

    if count == 0 || free_count < 0 || free_count as usize > count {
        return Vec::new();
    }

    let mut words = { header.inline_flags }.to_vec();

    if flags != 0 {
        words = read_elements(flags, count.div_ceil(32), 4).iter().map(|(_, word)| u32::from_bytes(word)).collect();
    }

    let is_used = |index: usize| free_count == 0 || words.get(index / 32).is_some_and(|word| (word >> (index % 32)) & 1 != 0);

    read_elements(elements.data(), count, stride).into_iter().enumerate().filter(|(index, _)| is_used(*index)).map(|(_, element)| element).collect()
}

const CONTAINER_SIZE: usize = layout::CONTAINER_SIZE as usize;

#[repr(C, packed)]
pub struct TMap<K, V, const VALUE_OFFSET: usize, const STRIDE: usize> {
    bytes: [u8; CONTAINER_SIZE],
    entries: PhantomData<fn() -> (K, V)>,
}

impl<K, V, const VALUE_OFFSET: usize, const STRIDE: usize> Clone for TMap<K, V, VALUE_OFFSET, STRIDE> {
    fn clone(&self) -> Self {
        *self
    }
}

impl<K, V, const VALUE_OFFSET: usize, const STRIDE: usize> Copy for TMap<K, V, VALUE_OFFSET, STRIDE> {}

impl<K, V, const VALUE_OFFSET: usize, const STRIDE: usize> UnrealType for TMap<K, V, VALUE_OFFSET, STRIDE> {}

impl<K: UnrealType, V: UnrealType, const VALUE_OFFSET: usize, const STRIDE: usize> TMap<K, V, VALUE_OFFSET, STRIDE> {
    pub fn to_vec(&self) -> Vec<(K, V)> {
        set_elements(&self.bytes, STRIDE).iter().map(|(address, element)| {
            let key = K::from_bytes(element).decrypted_at(*address);
            let value = V::from_bytes(&element[VALUE_OFFSET..]).decrypted_at(address + VALUE_OFFSET as u64);

            (key, value)
        }).collect()
    }
}

#[repr(C, packed)]
pub struct TSet<T, const STRIDE: usize> {
    bytes: [u8; CONTAINER_SIZE],
    entries: PhantomData<fn() -> T>,
}

impl<T, const STRIDE: usize> Clone for TSet<T, STRIDE> {
    fn clone(&self) -> Self {
        *self
    }
}

impl<T, const STRIDE: usize> Copy for TSet<T, STRIDE> {}

impl<T, const STRIDE: usize> UnrealType for TSet<T, STRIDE> {}

impl<T: UnrealType, const STRIDE: usize> TSet<T, STRIDE> {
    pub fn to_vec(&self) -> Vec<T> {
        set_elements(&self.bytes, STRIDE).iter().map(|(address, element)| T::from_bytes(element).decrypted_at(*address)).collect()
    }
}
