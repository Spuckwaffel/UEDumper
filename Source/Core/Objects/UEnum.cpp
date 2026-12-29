#include "Core/Objects/UEnum.hpp"

#include <cstring>

namespace
{
	constexpr int32_t maximumEnumEntries = 65536;
}

std::vector<std::pair<std::string, int64_t>> UEnum::Entries() const
{
	std::vector<std::pair<std::string, int64_t>> entries;

	const auto& enumOffsets = engine->Offsets().enumeration;

	const bool hasSeparateValues = enumOffsets.valuesPointerOffset >= 0;
	const uint64_t pointerMask = hasSeparateValues ? ~uint64_t{ 1 } : ~uint64_t{ 0 };

	const auto namesData = ReadPointer(enumOffsets.names) & pointerMask;
	const auto namesCount = ReadMember<int32_t>(enumOffsets.names + enumOffsets.namesCountOffset);

	if (!namesData || namesCount <= 0 || namesCount > maximumEnumEntries)
		return entries;

	const auto entrySize = static_cast<size_t>(enumOffsets.entryStride);

	std::vector<uint8_t> entryBytes(entrySize * namesCount);
	engine->GetProcess().Read(namesData, entryBytes.data(), entryBytes.size());

	std::vector<int64_t> separateValues;

	if (hasSeparateValues)
	{
		const auto valuesData = ReadPointer(enumOffsets.names + enumOffsets.valuesPointerOffset) & pointerMask;
		if (!valuesData)
			return entries;

		separateValues.resize(static_cast<size_t>(namesCount));
		engine->GetProcess().Read(valuesData, separateValues.data(), separateValues.size() * sizeof(int64_t));
	}

	entries.reserve(namesCount);

	for (int32_t index = 0; index < namesCount; index++)
	{
		const uint8_t* entry = entryBytes.data() + entrySize * index;

		int64_t value = index;

		if (hasSeparateValues)
			value = separateValues[static_cast<size_t>(index)];
		else if (enumOffsets.entryValueSize == 1)
			value = entry[enumOffsets.entryValueOffset];
		else if (enumOffsets.entryValueSize == 8)
			std::memcpy(&value, entry + enumOffsets.entryValueOffset, sizeof(value));

		entries.emplace_back(engine->Names().ToString(engine->DecodeName(entry, namesData + entrySize * index)), value);
	}

	return entries;
}
