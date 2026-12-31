#include "../SDK.h"
#include "Decryption.h"
#include "Offsets.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <string_view>

#ifdef _WIN32
extern "C" __declspec(dllimport) void* __stdcall GetModuleHandleA(const char* moduleName);
#else
#include <link.h>
#include <strings.h>
#endif

namespace
{
	constexpr int maximumOuterDepth = 64;
	constexpr int maximumSuperDepth = 256;
	constexpr int maximumNameLength = 4095;
	constexpr int legacyElementsPerChunk = 0x4000;
	constexpr int legacyNameLength = 1024;

	bool IsSameName(const std::string_view left, const std::string_view right)
	{
		const auto fold = [](const char character)
		{ return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character; };

		return std::ranges::equal(left, right, {}, fold, fold);
	}

#ifdef _WIN32
	uintptr_t FindModuleBase(const char* moduleName)
	{
		return reinterpret_cast<uintptr_t>(GetModuleHandleA(*moduleName ? moduleName : nullptr));
	}
#else
	uintptr_t FindModuleBase(const char* moduleName)
	{
		struct Search
		{
			const char* moduleName;
			uintptr_t base;
		};

		Search search{ moduleName, 0 };

		dl_iterate_phdr(
		    [](dl_phdr_info* module, size_t, void* context)
		    {
			    auto* search = static_cast<Search*>(context);

			    if (*search->moduleName)
			    {
				    const char* path = module->dlpi_name ? module->dlpi_name : "";
				    const char* separator = std::strrchr(path, '/');

				    if (strcasecmp(separator ? separator + 1 : path, search->moduleName) != 0)
					    return 0;
			    }

			    uintptr_t lowestSegment = UINTPTR_MAX;

			    for (int index = 0; index < module->dlpi_phnum; index++)
			    {
				    if (module->dlpi_phdr[index].p_type == PT_LOAD)
					    lowestSegment = std::min<uintptr_t>(lowestSegment, module->dlpi_phdr[index].p_vaddr & ~uintptr_t{ 0xFFF });
			    }

			    search->base = module->dlpi_addr + lowestSegment;

			    return 1;
		    },
		    &search);

		return search.base;
	}
#endif

	uintptr_t ImageBase()
	{
		static const auto imageBase = FindModuleBase("");

		return imageBase;
	}

	template <typename T>
	T Read(const uintptr_t address)
	{
		T value{};
		std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));

		return value;
	}

	uintptr_t ReadPointer(const uintptr_t address, uint64_t (*decrypt)(uint64_t, uint64_t))
	{
		return static_cast<uintptr_t>(decrypt(Read<uint64_t>(address), address));
	}

	uintptr_t ReadMemberPointer(const void* object, const int offset, uint64_t (*decrypt)(uint64_t, uint64_t))
	{
		return ReadPointer(reinterpret_cast<uintptr_t>(object) + offset, decrypt);
	}

	uintptr_t ObjectArray()
	{
		SDKDecryption::Initialize();

		static const auto moduleBase = static_cast<uintptr_t>(SDKDecryption::Memory::ModuleBaseAddress(Offsets::GObjectsModule));
		const uintptr_t objectArray = moduleBase + Offsets::GObjects;

		return static_cast<uintptr_t>(SDKDecryption::GObjectsAddress(objectArray, objectArray));
	}

	uintptr_t ObjectList()
	{
		const uintptr_t listAddress = ObjectArray() + Offsets::ObjectArray::ObjectsOffset;

		if (Offsets::ObjectArray::InlineChunks)
			return listAddress;

		return static_cast<uintptr_t>(SDKDecryption::GObjectsObjects(Read<uint64_t>(listAddress) ^ Offsets::ObjectArray::PointerXorKey, listAddress));
	}

	uintptr_t NamePool()
	{
		SDKDecryption::Initialize();

		static const auto moduleBase = static_cast<uintptr_t>(SDKDecryption::Memory::ModuleBaseAddress(Offsets::GNamesModule));
		const uintptr_t namePool = moduleBase + Offsets::GNames;

		return static_cast<uintptr_t>(SDKDecryption::GNamesAddress(namePool, namePool));
	}

	uintptr_t ObjectItem(const int32_t index)
	{
		using namespace Offsets::ObjectArray;

		const uintptr_t list = ObjectList();

		if (!Chunked)
			return static_cast<uintptr_t>(SDKDecryption::GObjectsItemAddress(list + static_cast<uintptr_t>(index) * ItemStride, static_cast<uint64_t>(index)));

		const auto chunk = ReadPointer(list + sizeof(uintptr_t) * (index / ElementsPerChunk), &SDKDecryption::GObjectsChunk);
		const uintptr_t item = chunk ? chunk + ChunkPadding + static_cast<uintptr_t>(index % ElementsPerChunk) * ItemStride : 0;

		return static_cast<uintptr_t>(SDKDecryption::GObjectsItemAddress(item, static_cast<uint64_t>(index)));
	}

	uintptr_t DecodeObjectItem(const uintptr_t item)
	{
		using namespace Offsets::ObjectArray;

		if (!PackedItems)
			return static_cast<uintptr_t>(SDKDecryption::GObjectsItem(Read<uint64_t>(item + ObjectPointerOffset), item));

		const auto flagsAndReferenceCount = Read<uint64_t>(item);
		const auto objectPointerLow = Read<uint32_t>(item + 8);
		const uint64_t objectPointerHigh = (flagsAndReferenceCount >> 32) & 0x1FFF;

		return static_cast<uintptr_t>(SDKDecryption::GObjectsItem(objectPointerHigh << 35 | static_cast<uint64_t>(objectPointerLow) << 3, item));
	}

	void AppendUtf8(std::string& text, const uint32_t codePoint)
	{
		if (codePoint < 0x80)
		{
			text += static_cast<char>(codePoint);
		}
		else if (codePoint < 0x800)
		{
			text += static_cast<char>(0xC0 | (codePoint >> 6));
			text += static_cast<char>(0x80 | (codePoint & 0x3F));
		}
		else if (codePoint < 0x10000)
		{
			text += static_cast<char>(0xE0 | (codePoint >> 12));
			text += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
			text += static_cast<char>(0x80 | (codePoint & 0x3F));
		}
		else
		{
			text += static_cast<char>(0xF0 | (codePoint >> 18));
			text += static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F));
			text += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
			text += static_cast<char>(0x80 | (codePoint & 0x3F));
		}
	}

	std::string ReadWideName(const char16_t* wideText, const int length)
	{
		std::string text;
		text.reserve(static_cast<size_t>(length));

		for (int index = 0; index < length; index++)
		{
			uint32_t codePoint = wideText[index];

			const bool isHighSurrogate = codePoint >= 0xD800 && codePoint <= 0xDBFF;

			if (isHighSurrogate && index + 1 < length)
			{
				const uint32_t lowSurrogate = wideText[index + 1];

				if (lowSurrogate >= 0xDC00 && lowSurrogate <= 0xDFFF)
				{
					codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (lowSurrogate - 0xDC00);
					index++;
				}
			}

			AppendUtf8(text, codePoint);
		}

		return text;
	}

	std::string DecryptCharacters(std::string bytes, const bool wide)
	{
		if (!SDKDecryption::hasCharacterHook)
			return bytes;

		const size_t characterSize = wide ? sizeof(char16_t) : sizeof(char);
		const size_t length = bytes.size() / characterSize;

		for (size_t position = 0; position < length; position++)
		{
			uint64_t character = 0;
			std::memcpy(&character, bytes.data() + position * characterSize, characterSize);

			character = SDKDecryption::FNameCharacter(character, position, length, wide);
			std::memcpy(bytes.data() + position * characterSize, &character, characterSize);
		}

		return bytes;
	}

	std::string ReadPoolName(const uint32_t index)
	{
		using namespace Offsets::NamePool;

		const uint32_t blockIndex = index >> BlockBits;
		const uint32_t slotIndex = index & ((1u << BlockBits) - 1);

		const auto block = ReadPointer(NamePool() + BlocksOffset + sizeof(uintptr_t) * blockIndex, &SDKDecryption::GNamesBlock);
		const uintptr_t defaultEntry = block ? block + static_cast<uintptr_t>(slotIndex) * EntryStride + EntryHeaderOffset : 0;

		const auto entry = static_cast<uintptr_t>(SDKDecryption::GNamesEntryAddress(defaultEntry, index));
		if (!entry)
			return {};

		const auto header = static_cast<uint16_t>(SDKDecryption::FNameHeader(Read<uint16_t>(entry), entry));
		const bool isWide = (header & 1) != 0;
		const int length = header >> LengthShift;

		if (length <= 0 || length > maximumNameLength)
			return {};

		std::string bytes(reinterpret_cast<const char*>(entry + sizeof(header)), static_cast<size_t>(length) * (isWide ? sizeof(char16_t) : sizeof(char)));
		bytes = SDKDecryption::FNameEntry(DecryptCharacters(std::move(bytes), isWide), index);

		if (!isWide)
			return bytes;

		std::u16string wideName(bytes.size() / sizeof(char16_t), u'\0');
		std::memcpy(wideName.data(), bytes.data(), wideName.size() * sizeof(char16_t));

		return ReadWideName(wideName.data(), static_cast<int>(wideName.size()));
	}

	std::string ReadLegacyName(const uint32_t index)
	{
		using namespace Offsets::NamePool;

		const uintptr_t arrayAddress = NamePool() + LegacyChunksOffset;

		uintptr_t entries = 0;
		uint32_t entryIndex = index;
		uintptr_t defaultEntry = 0;

		if (PoolKind == Kind::LegacyOffsets)
		{
			const uintptr_t poolBase = ReadPointer(arrayAddress, &SDKDecryption::GNamesBlock);
			const auto poolSize = *reinterpret_cast<const uint32_t*>(arrayAddress + sizeof(uintptr_t));

			uint32_t offset = index;

			if (index < static_cast<uint32_t>(LegacyHardcodedNames))
			{
				const auto* hardcodedOffsets = reinterpret_cast<const uint32_t*>(NamePool() - sizeof(uint32_t) * LegacyHardcodedNames);

				offset = hardcodedOffsets[index];
			}

			const bool isValidOffset = offset != 0 && offset % sizeof(uint32_t) == 0 && offset <= poolSize;

			if (poolBase && isValidOffset)
				defaultEntry = poolBase + offset;
		}
		else if (PoolKind == Kind::LegacyFlat)
		{
			entries = ReadPointer(arrayAddress, &SDKDecryption::GNamesBlock);
		}
		else
		{
			const uintptr_t chunkTable = PoolKind == Kind::LegacyChunkTable ? ReadPointer(arrayAddress, &SDKDecryption::GNamesBlock) : arrayAddress;

			if (chunkTable)
				entries = ReadPointer(chunkTable + sizeof(uintptr_t) * (index / legacyElementsPerChunk), &SDKDecryption::GNamesBlock);

			entryIndex = index % legacyElementsPerChunk;
		}

		if (entries)
			defaultEntry = ReadPointer(entries + sizeof(uintptr_t) * entryIndex, &SDKDecryption::GNamesEntry);

		const auto entry = static_cast<uintptr_t>(SDKDecryption::GNamesEntryAddress(defaultEntry, index));
		if (!entry)
			return {};

		std::string name(reinterpret_cast<const char*>(entry + LegacyNameOffset), legacyNameLength);
		name = SDKDecryption::FNameEntry(DecryptCharacters(std::move(name), false), index);
		name.resize(strnlen(name.data(), name.size()));

		return name;
	}

	std::string NameToString(const uintptr_t address, uint64_t (*decrypt)(uint64_t, uint64_t))
	{
		SDKDecryption::Initialize();

		constexpr size_t nameSize = Offsets::Name::Size;

		std::array<uint8_t, (nameSize > sizeof(uint64_t) ? nameSize : sizeof(uint64_t))> bytes{};
		std::memcpy(bytes.data(), reinterpret_cast<const void*>(address), nameSize);

		uint64_t raw = 0;
		std::memcpy(&raw, bytes.data(), sizeof(raw));

		raw = decrypt(raw, address);
		std::memcpy(bytes.data(), &raw, sizeof(raw));

		constexpr bool isPool = Offsets::NamePool::PoolKind == Offsets::NamePool::Kind::Pool;
		constexpr bool usesDisplayIndex = !isPool && Offsets::Name::DisplayIndex >= 0;
		constexpr int indexOffset = usesDisplayIndex ? Offsets::Name::DisplayIndex : Offsets::Name::ComparisonIndex;

		uint32_t index = 0;
		std::memcpy(&index, bytes.data() + indexOffset, sizeof(index));

		std::string text;

		if constexpr (SDKDecryption::hasResolveHook)
			text = SDKDecryption::GNamesResolve(index);

		if (text.empty())
			text = isPool ? ReadPoolName(index) : ReadLegacyName(index);

		if constexpr (Offsets::Name::Number >= 0)
		{
			int32_t number = 0;
			std::memcpy(&number, bytes.data() + Offsets::Name::Number, sizeof(number));

			if (number > 0)
				text += "_" + std::to_string(number - 1);
		}

		return text;
	}
}

uint64_t SDKDecryption::Memory::BaseAddress()
{
	return ImageBase();
}

uint64_t SDKDecryption::Memory::ModuleBaseAddress(const char* moduleName)
{
	return *moduleName ? FindModuleBase(moduleName) : ImageBase();
}

std::string FName::ToString() const
{
	return NameToString(reinterpret_cast<uintptr_t>(this), &SDKDecryption::FNameRecord);
}

int32_t UObject::ObjectCount()
{
	const uintptr_t countAddress = ObjectArray() + Offsets::ObjectArray::NumElementsOffset;
	const auto count = static_cast<uint32_t>(Read<int32_t>(countAddress));

	return static_cast<int32_t>(SDKDecryption::GObjectsNumElements(count, countAddress));
}

UObject* UObject::ObjectAt(const int32_t index)
{
	if (index < 0 || index >= ObjectCount())
		return nullptr;

	const auto item = ObjectItem(index);
	if (!item)
		return nullptr;

	return reinterpret_cast<UObject*>(DecodeObjectItem(item));
}

UObject* UObject::FindObjectByPath(const std::string& pathName)
{
	const auto nameStart = pathName.find_last_of('.');
	const auto objectName = nameStart == std::string::npos ? pathName : pathName.substr(nameStart + 1);

	const int32_t objectCount = ObjectCount();

	for (int32_t index = 0; index < objectCount; index++)
	{
		auto* object = ObjectAt(index);
		if (!object || !IsSameName(object->GetName(), objectName))
			continue;

		if (IsSameName(object->GetPathName(), pathName))
			return object;
	}

	return nullptr;
}

std::string UObject::GetName() const
{
	return NameToString(reinterpret_cast<uintptr_t>(this) + Offsets::Object::Name, &SDKDecryption::UObjectNamePrivate);
}

std::string UObject::GetPathName() const
{
	std::string path = GetName();

	const UObject* outer = GetOuter();

	for (int depth = 0; outer && depth < maximumOuterDepth; depth++)
	{
		path = outer->GetName() + "." + path;
		outer = outer->GetOuter();
	}

	return path;
}

UClass* UObject::GetClass() const
{
	SDKDecryption::Initialize();

	return reinterpret_cast<UClass*>(ReadMemberPointer(this, Offsets::Object::Class, &SDKDecryption::UObjectClassPrivate));
}

UObject* UObject::GetOuter() const
{
	SDKDecryption::Initialize();

	return reinterpret_cast<UObject*>(ReadMemberPointer(this, Offsets::Object::Outer, &SDKDecryption::UObjectOuterPrivate));
}

bool UObject::IsA(const UClass* baseClass) const
{
	auto currentClass = reinterpret_cast<uintptr_t>(GetClass());

	for (int depth = 0; currentClass && depth < maximumSuperDepth; depth++)
	{
		if (currentClass == reinterpret_cast<uintptr_t>(baseClass))
			return true;

		currentClass = ReadPointer(currentClass + Offsets::Struct::SuperStruct, &SDKDecryption::UStructSuperStruct);
	}

	return false;
}

void UObject::ProcessEvent(UFunction* function, void* parameters) const
{
	if (Offsets::ProcessEventIndex < 0 || !function)
		return;

	using ProcessEventFunction = void (*)(const UObject*, UFunction*, void*);

	const auto* vtable = *reinterpret_cast<ProcessEventFunction const* const*>(this);

	vtable[Offsets::ProcessEventIndex](this, function, parameters);
}
