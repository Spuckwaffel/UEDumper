#pragma once

#include "MDK/MDK.hpp"
#include "MDK/Memory.hpp"
#include "Runtime/Decryption.hpp"
#include "Runtime/Layout.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace MDKRuntime
{
	struct NameValue
	{
		uint32_t comparisonIndex = 0;
		int32_t number = 0;
		uint32_t displayIndex = 0;
	};

	namespace Detail
	{
		constexpr int maximumNameLength = 4095;
		constexpr uint32_t legacyElementsPerChunk = 0x4000;
		constexpr size_t legacyNameLength = 1024;
		constexpr int maximumOuterDepth = 256;
		constexpr int maximumSuperDepth = 256;

		struct State
		{
			bool initialized = false;
			uint64_t objectArray = 0;
			uint64_t objects = 0;
			uint64_t namePool = 0;
			int32_t objectCount = 0;
			std::unordered_map<uint32_t, std::string> names;
			std::unordered_map<uint64_t, std::string> classNames;
		};

		inline State& RuntimeState()
		{
			static State state;
			return state;
		}

		inline bool IsSameName(const std::string_view left, const std::string_view right)
		{
			const auto fold = [](const char character)
			{ return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character; };

			return std::ranges::equal(left, right, {}, fold, fold);
		}

		inline uint64_t ReadPointer(const uint64_t address)
		{
			return Memory::Read<uint64_t>(address);
		}

		inline void AppendUtf8(std::string& text, const uint32_t codePoint)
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

		inline std::string Utf16ToUtf8(const char16_t* wideText, const size_t length)
		{
			std::string text;
			text.reserve(length);

			for (size_t index = 0; index < length; index++)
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

		inline std::string DecryptCharacters(std::string bytes, const bool wide)
		{
			if constexpr (!MDKDecryption::hasCharacterHook)
				return bytes;

			const size_t characterSize = wide ? sizeof(char16_t) : sizeof(char);
			const size_t length = bytes.size() / characterSize;

			for (size_t position = 0; position < length; position++)
			{
				uint64_t character = 0;
				std::memcpy(&character, bytes.data() + position * characterSize, characterSize);

				character = MDKDecryption::FNameCharacter(character, position, length, wide);
				std::memcpy(bytes.data() + position * characterSize, &character, characterSize);
			}

			return bytes;
		}

		inline uint64_t EntryAddress(const uint64_t defaultEntry, const uint32_t index)
		{
			return MDKDecryption::GNamesEntryAddress(defaultEntry, index);
		}

		inline std::string ReadPoolEntry(const uint32_t index)
		{
			const uint32_t blockIndex = index >> MDKLayout::blockBits;
			const uint32_t slotIndex = index & ((1u << MDKLayout::blockBits) - 1);

			const uint64_t blockAddress = RuntimeState().namePool + MDKLayout::blocksOffset + 8ull * blockIndex;
			const uint64_t block = MDKDecryption::GNamesBlock(ReadPointer(blockAddress), blockAddress);
			const uint64_t defaultEntry = block ? block + static_cast<uint64_t>(slotIndex) * MDKLayout::entryStride + MDKLayout::entryHeaderOffset : 0;

			const uint64_t entry = EntryAddress(defaultEntry, index);
			if (!entry)
				return {};

			const auto header = static_cast<uint16_t>(MDKDecryption::FNameHeader(Memory::Read<uint16_t>(entry), entry));

			const bool isWide = (header & 1) != 0;
			const int length = header >> MDKLayout::lengthShift;

			if (length > maximumNameLength)
				return {};

			std::string bytes(static_cast<size_t>(length) * (isWide ? sizeof(char16_t) : sizeof(char)), '\0');
			Memory::Read(entry + sizeof(header), bytes.data(), bytes.size());

			bytes = MDKDecryption::FNameEntry(DecryptCharacters(std::move(bytes), isWide), index);

			if (!isWide)
				return bytes;

			std::u16string wideName(bytes.size() / sizeof(char16_t), u'\0');
			std::memcpy(wideName.data(), bytes.data(), wideName.size() * sizeof(char16_t));

			return Utf16ToUtf8(wideName.data(), wideName.size());
		}

		inline std::string ReadLegacyEntry(const uint32_t index)
		{
			const uint64_t arrayAddress = RuntimeState().namePool + MDKLayout::legacyChunksOffset;

			const auto readBlock = [](const uint64_t pointerAddress)
			{
				return MDKDecryption::GNamesBlock(ReadPointer(pointerAddress), pointerAddress);
			};

			uint64_t entries = 0;
			uint32_t entryIndex = index;
			uint64_t defaultEntry = 0;

			if constexpr (MDKLayout::namePoolKind == MDKLayout::NamePoolKind::LegacyOffsets)
			{
				const uint64_t poolBase = readBlock(arrayAddress);
				const auto poolSize = Memory::Read<uint32_t>(arrayAddress + 8ull);

				uint32_t offset = index;

				if (index < static_cast<uint32_t>(MDKLayout::legacyHardcodedNames))
				{
					const uint64_t hardcodedOffsets = RuntimeState().namePool - sizeof(uint32_t) * static_cast<uint64_t>(MDKLayout::legacyHardcodedNames);

					offset = Memory::Read<uint32_t>(hardcodedOffsets + sizeof(uint32_t) * static_cast<uint64_t>(index));
				}

				const bool isValidOffset = offset != 0 && offset % sizeof(uint32_t) == 0 && offset <= poolSize;

				if (poolBase && isValidOffset)
					defaultEntry = poolBase + offset;
			}
			else if constexpr (MDKLayout::namePoolKind == MDKLayout::NamePoolKind::LegacyFlat)
			{
				entries = readBlock(arrayAddress);
			}
			else
			{
				const uint32_t chunkIndex = index / legacyElementsPerChunk;
				entryIndex = index % legacyElementsPerChunk;

				const uint64_t chunkTable = MDKLayout::namePoolKind == MDKLayout::NamePoolKind::LegacyChunkTable ? readBlock(arrayAddress) : arrayAddress;

				if (chunkTable)
					entries = readBlock(chunkTable + 8ull * chunkIndex);
			}

			if (entries)
			{
				const uint64_t entryPointerAddress = entries + 8ull * entryIndex;
				defaultEntry = MDKDecryption::GNamesEntry(ReadPointer(entryPointerAddress), entryPointerAddress);
			}

			const uint64_t entry = EntryAddress(defaultEntry, index);
			if (!entry)
				return {};

			std::string name(legacyNameLength, '\0');
			Memory::Read(entry + MDKLayout::legacyNameOffset, name.data(), name.size());

			name = MDKDecryption::FNameEntry(DecryptCharacters(std::move(name), false), index);
			name.resize(strnlen(name.data(), name.size()));

			return name;
		}

		inline uint64_t DecodeItem(const uint8_t* item)
		{
			if constexpr (MDKLayout::objectsPackedItems)
			{
				uint64_t flagsAndReferenceCount = 0;
				uint32_t objectPointerLow = 0;

				std::memcpy(&flagsAndReferenceCount, item, sizeof(flagsAndReferenceCount));
				std::memcpy(&objectPointerLow, item + 8, sizeof(objectPointerLow));

				const uint64_t objectPointerHigh = (flagsAndReferenceCount >> 32) & 0x1FFF;

				return objectPointerHigh << 35 | static_cast<uint64_t>(objectPointerLow) << 3;
			}

			uint64_t objectPointer = 0;
			std::memcpy(&objectPointer, item + MDKLayout::objectPointerOffset, sizeof(objectPointer));

			return objectPointer;
		}

		inline uint64_t ChunkAddress(const int32_t chunkIndex)
		{
			const uint64_t chunkPointerAddress = RuntimeState().objects + 8ull * chunkIndex;

			return MDKDecryption::GObjectsChunk(ReadPointer(chunkPointerAddress), chunkPointerAddress);
		}

		inline uint64_t DefaultItemAddress(const int32_t index)
		{
			if constexpr (!MDKLayout::objectsChunked)
				return RuntimeState().objects + static_cast<uint64_t>(index) * MDKLayout::itemStride;

			const uint64_t chunk = ChunkAddress(index / MDKLayout::elementsPerChunk);
			if (!chunk)
				return 0;

			return chunk + MDKLayout::chunkPadding + static_cast<uint64_t>(index % MDKLayout::elementsPerChunk) * MDKLayout::itemStride;
		}

		inline const std::string& ClassName(const uint64_t classAddress);
	}

	inline int32_t ObjectCount()
	{
		auto& state = Detail::RuntimeState();

		if (!state.objectArray)
			return 0;

		const uint64_t countAddress = state.objectArray + MDKLayout::numElementsOffset;
		const auto count = static_cast<uint32_t>(Memory::Read<int32_t>(countAddress));

		state.objectCount = static_cast<int32_t>(MDKDecryption::GObjectsNumElements(count, countAddress));

		return state.objectCount;
	}

	inline bool Initialize()
	{
		auto& state = Detail::RuntimeState();

		if (state.initialized)
			return true;

		if (!Memory::IsAttached() || !MDKLayout::gObjectsRva || !MDKLayout::gNamesRva)
			return false;

		const uint64_t objectsBase = Memory::ModuleBaseAddress(MDKLayout::gObjectsModule);
		const uint64_t namesBase = Memory::ModuleBaseAddress(MDKLayout::gNamesModule);

		if (!objectsBase || !namesBase)
			return false;

		MDKDecryption::Initialize();

		const uint64_t objectsLocation = objectsBase + MDKLayout::gObjectsRva;
		const uint64_t namesLocation = namesBase + MDKLayout::gNamesRva;

		state.objectArray = MDKDecryption::GObjectsAddress(objectsLocation, objectsLocation);
		state.namePool = MDKDecryption::GNamesAddress(namesLocation, namesLocation);

		const uint64_t listAddress = state.objectArray + MDKLayout::objectsOffset;

		if constexpr (MDKLayout::objectsInlineChunks)
			state.objects = listAddress;
		else
			state.objects = MDKDecryption::GObjectsObjects(Detail::ReadPointer(listAddress) ^ MDKLayout::pointerXorKey, listAddress);

		state.initialized = state.objects != 0 && ObjectCount() > 0;

		return state.initialized;
	}

	inline uint64_t ObjectAt(const int32_t index)
	{
		if (index < 0 || index >= Detail::RuntimeState().objectCount)
			return 0;

		const uint64_t item = MDKDecryption::GObjectsItemAddress(Detail::DefaultItemAddress(index), static_cast<uint64_t>(index));
		if (!item)
			return 0;

		std::array<uint8_t, MDKLayout::itemStride> itemBytes{};
		Memory::Read(item, itemBytes.data(), itemBytes.size());

		return MDKDecryption::GObjectsItem(Detail::DecodeItem(itemBytes.data()), item);
	}

	inline std::vector<uint64_t> Objects()
	{
		const int32_t count = ObjectCount();

		if (count <= 0)
			return {};

		std::vector<uint64_t> objectAddresses(static_cast<size_t>(count));

		if constexpr (MDKDecryption::hasItemAddressHook)
		{
			for (int32_t index = 0; index < count; index++)
				objectAddresses[index] = ObjectAt(index);

			return objectAddresses;
		}

		constexpr auto itemStride = static_cast<size_t>(MDKLayout::itemStride);

		std::vector<uint8_t> items(static_cast<size_t>(count) * itemStride);
		std::vector<uint64_t> itemAddresses(static_cast<size_t>(count));

		const uint64_t objects = Detail::RuntimeState().objects;

		if constexpr (!MDKLayout::objectsChunked)
		{
			Memory::Read(objects, items.data(), items.size());

			for (size_t index = 0; index < itemAddresses.size(); index++)
				itemAddresses[index] = objects + index * itemStride;
		}
		else
		{
			const int32_t chunkCount = (count + MDKLayout::elementsPerChunk - 1) / MDKLayout::elementsPerChunk;

			for (int32_t chunkIndex = 0; chunkIndex < chunkCount; chunkIndex++)
			{
				const int32_t firstIndex = chunkIndex * MDKLayout::elementsPerChunk;
				const int32_t itemCount = std::min(MDKLayout::elementsPerChunk, count - firstIndex);

				const uint64_t chunk = Detail::ChunkAddress(chunkIndex);
				if (!chunk)
					continue;

				const uint64_t firstItem = chunk + MDKLayout::chunkPadding;

				Memory::Read(firstItem, items.data() + firstIndex * itemStride, static_cast<size_t>(itemCount) * itemStride);

				for (int32_t offset = 0; offset < itemCount; offset++)
					itemAddresses[firstIndex + offset] = firstItem + offset * itemStride;
			}
		}

		for (int32_t index = 0; index < count; index++)
		{
			const uint64_t objectAddress = Detail::DecodeItem(items.data() + index * itemStride);

			objectAddresses[index] = MDKDecryption::GObjectsItem(objectAddress, itemAddresses[index]);
		}

		return objectAddresses;
	}

	inline const std::string& ResolveName(const uint32_t index)
	{
		auto& names = Detail::RuntimeState().names;

		if (const auto cached = names.find(index); cached != names.end())
			return cached->second;

		std::string name;

		if constexpr (MDKDecryption::hasResolveHook)
			name = MDKDecryption::GNamesResolve(index);

		if (name.empty())
			name = MDKLayout::namePoolKind == MDKLayout::NamePoolKind::Pool ? Detail::ReadPoolEntry(index) : Detail::ReadLegacyEntry(index);

		return names.emplace(index, std::move(name)).first->second;
	}

	inline NameValue DecodeName(const uint8_t* bytes)
	{
		NameValue name;

		if constexpr (MDKLayout::nameComparisonIndexOffset >= 0)
			std::memcpy(&name.comparisonIndex, bytes + MDKLayout::nameComparisonIndexOffset, sizeof(name.comparisonIndex));

		if constexpr (MDKLayout::nameNumberOffset >= 0)
			std::memcpy(&name.number, bytes + MDKLayout::nameNumberOffset, sizeof(name.number));

		if constexpr (MDKLayout::nameDisplayIndexOffset >= 0)
			std::memcpy(&name.displayIndex, bytes + MDKLayout::nameDisplayIndexOffset, sizeof(name.displayIndex));
		else
			name.displayIndex = name.comparisonIndex;

		return name;
	}

	inline NameValue ReadName(const uint64_t address, uint64_t (*decrypt)(uint64_t, uint64_t) = &MDKDecryption::FNameRecord)
	{
		std::array<uint8_t, std::max<size_t>(MDKLayout::nameSize, sizeof(uint64_t))> bytes{};
		Memory::Read(address, bytes.data(), MDKLayout::nameSize);

		uint64_t raw = 0;
		std::memcpy(&raw, bytes.data(), sizeof(raw));

		raw = decrypt(raw, address);
		std::memcpy(bytes.data(), &raw, sizeof(raw));

		return DecodeName(bytes.data());
	}

	inline std::string ToString(const NameValue& name)
	{
		constexpr bool useDisplayIndex = MDKLayout::namePoolKind != MDKLayout::NamePoolKind::Pool && MDKLayout::casePreservingName;

		auto text = ResolveName(useDisplayIndex ? name.displayIndex : name.comparisonIndex);

		if (name.number > 0)
			text += "_" + std::to_string(name.number - 1);

		return text;
	}

	inline uint64_t ClassOf(const uint64_t object)
	{
		const uint64_t address = object + MDKLayout::objectClassOffset;

		return MDKDecryption::UObjectClassPrivate(Detail::ReadPointer(address), address);
	}

	inline uint64_t OuterOf(const uint64_t object)
	{
		const uint64_t address = object + MDKLayout::objectOuterOffset;

		return MDKDecryption::UObjectOuterPrivate(Detail::ReadPointer(address), address);
	}

	inline uint64_t SuperOf(const uint64_t structure)
	{
		const uint64_t address = structure + MDKLayout::structSuperOffset;

		return MDKDecryption::UStructSuperStruct(Detail::ReadPointer(address), address);
	}

	inline std::string NameOf(const uint64_t object)
	{
		if (!object)
			return "None";

		return ToString(ReadName(object + MDKLayout::objectNameOffset, &MDKDecryption::UObjectNamePrivate));
	}

	inline const std::string& Detail::ClassName(const uint64_t classAddress)
	{
		auto& classNames = RuntimeState().classNames;

		if (const auto cached = classNames.find(classAddress); cached != classNames.end())
			return cached->second;

		return classNames.emplace(classAddress, NameOf(classAddress)).first->second;
	}

	inline std::string PathName(const uint64_t object)
	{
		std::vector<std::string> names{ NameOf(object) };

		uint64_t outer = OuterOf(object);

		for (int depth = 0; outer && depth < Detail::maximumOuterDepth; depth++)
		{
			names.push_back(NameOf(outer));
			outer = OuterOf(outer);
		}

		std::string path;

		for (auto name = names.rbegin(); name != names.rend(); ++name)
		{
			if (!path.empty())
				path += '.';

			path += *name;
		}

		return path;
	}

	inline std::string FullName(const uint64_t object)
	{
		if (!object)
			return "None";

		return NameOf(ClassOf(object)) + " " + PathName(object);
	}

	inline bool IsA(const uint64_t object, const std::string_view className)
	{
		uint64_t currentClass = ClassOf(object);

		for (int depth = 0; currentClass && depth < Detail::maximumSuperDepth; depth++)
		{
			if (Detail::IsSameName(Detail::ClassName(currentClass), className))
				return true;

			currentClass = SuperOf(currentClass);
		}

		return false;
	}

	inline uint64_t FindObject(const std::string_view pathName)
	{
		const auto separator = pathName.rfind('.');
		const auto objectName = separator == std::string_view::npos ? pathName : pathName.substr(separator + 1);

		for (const uint64_t object : Objects())
		{
			if (!object || !Detail::IsSameName(NameOf(object), objectName))
				continue;

			if (Detail::IsSameName(PathName(object), pathName))
				return object;
		}

		return 0;
	}

	template <typename T>
	T FindObject(const std::string_view pathName)
	{
		return MDKHandler::Get<T>(FindObject(pathName));
	}

	inline std::vector<uint64_t> FindObjectsOfClass(const std::string_view className)
	{
		std::vector<uint64_t> matches;

		for (const uint64_t object : Objects())
		{
			if (!object)
				continue;

			const uint64_t objectClass = ClassOf(object);

			if (objectClass && Detail::IsSameName(Detail::ClassName(objectClass), className))
				matches.push_back(object);
		}

		return matches;
	}

	inline uint64_t FindEngine()
	{
		if constexpr (MDKLayout::gEngineRva != 0)
		{
			const uint64_t engineModuleBase = Memory::ModuleBaseAddress(MDKLayout::gEngineModule);

			if (engineModuleBase)
			{
				const uint64_t enginePointerAddress = engineModuleBase + MDKLayout::gEngineRva;
				const uint64_t engine = MDKDecryption::GEngine(Detail::ReadPointer(enginePointerAddress), enginePointerAddress);

				if (engine)
					return engine;
			}
		}

		for (const uint64_t object : Objects())
		{
			if (object && IsA(object, "Engine") && !Detail::IsSameName(NameOf(object).substr(0, 9), "Default__"))
				return object;
		}

		return 0;
	}

	inline uint64_t FindWorld()
	{
		if constexpr (MDKLayout::gWorldRva != 0)
		{
			const uint64_t worldModuleBase = Memory::ModuleBaseAddress(MDKLayout::gWorldModule);

			if (worldModuleBase)
			{
				const uint64_t worldPointerAddress = worldModuleBase + MDKLayout::gWorldRva;
				const uint64_t world = MDKDecryption::GWorld(Detail::ReadPointer(worldPointerAddress), worldPointerAddress);

				if (world)
					return world;
			}
		}

		if constexpr (MDKLayout::worldSignificanceManagersRva != 0)
		{
			constexpr uint64_t objectPointerMask = 0x0000FFFFFFFFFFFF;
			constexpr int32_t maximumElements = 4096;
			constexpr uint64_t inlineFlagsOffset = 0x10;
			constexpr uint64_t secondaryFlagsOffset = 0x20;
			constexpr uint64_t hashFieldsSize = 0x8;

			const uint64_t mapModuleBase = Memory::ModuleBaseAddress(MDKLayout::worldSignificanceManagersModule);
			const uint64_t mapAddress = mapModuleBase + MDKLayout::worldSignificanceManagersRva;
			const uint64_t elements = mapModuleBase ? Detail::ReadPointer(mapAddress) : 0;
			const int32_t elementCount = std::min(Memory::Read<int32_t>(mapAddress + 8), maximumElements);
			const uint64_t secondaryFlags = Detail::ReadPointer(mapAddress + secondaryFlagsOffset);
			const uint64_t flagsAddress = secondaryFlags ? secondaryFlags : mapAddress + inlineFlagsOffset;

			for (const uint64_t valueOffset : { uint64_t{ 0x8 }, uint64_t{ 0x10 } })
			{
				const uint64_t stride = valueOffset + sizeof(uint64_t) + hashFieldsSize;

				for (int32_t index = 0; elements && index < elementCount; index++)
				{
					const uint32_t allocationFlags = Memory::Read<uint32_t>(flagsAddress + static_cast<uint64_t>(index / 32) * sizeof(uint32_t));

					if (((allocationFlags >> (index % 32)) & 1) == 0)
						continue;

					const uint64_t manager = Memory::Read<uint64_t>(elements + static_cast<uint64_t>(index) * stride + valueOffset) & objectPointerMask;

					if (!manager)
						continue;

					const uint64_t world = OuterOf(manager);

					if (world && IsA(world, "World"))
						return world;
				}
			}
		}

		uint64_t fallbackWorld = 0;

		for (const uint64_t world : FindObjectsOfClass("World"))
		{
			if (Detail::IsSameName(NameOf(world).substr(0, 9), "Default__"))
				continue;

			if constexpr (MDKLayout::worldLevelCollectionsOffset < 0)
				return world;

			if (!fallbackWorld)
				fallbackWorld = world;

			const uint64_t collectionsAddress = world + MDKLayout::worldLevelCollectionsOffset;
			const uint64_t collectionsData = Detail::ReadPointer(collectionsAddress);
			const int32_t collectionsCount = Memory::Read<int32_t>(collectionsAddress + 8);

			if (collectionsData && collectionsCount > 0 && collectionsCount <= 64)
				return world;
		}

		return fallbackWorld;
	}
}
