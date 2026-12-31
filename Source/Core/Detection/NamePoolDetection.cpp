#include "Core/Detection/NamePoolDetection.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Detection/PointerValidation.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <string_view>
#include <tuple>
#include <vector>

namespace
{
	constexpr size_t comparisonIndexSampleCount = 80;
	constexpr uint32_t legacyElementsPerChunk = 0x4000;
	constexpr size_t legacyIdentifierLength = 32;
	constexpr int maximumHardcodedNames = 0x800;
	constexpr uint32_t minimumOffsetPoolSize = 0x1000;
	constexpr uint32_t maximumOffsetPoolSize = 0x40000000;

	bool HasNoneAt(const Process& process, const uint64_t entry, const int nameOffset)
	{
		std::array<char, 4> text{};
		process.Read(entry + nameOffset, text.data(), text.size());

		return EngineName::Equals(std::string_view(text.data(), text.size()), "None");
	}

	bool IsIdentifierAt(const Process& process, const uint64_t entry, const int nameOffset)
	{
		std::array<char, legacyIdentifierLength> text{};
		process.Read(entry + nameOffset, text.data(), text.size());

		const std::string_view name(text.data(), strnlen(text.data(), text.size()));

		if (name.empty() || !std::isalpha(static_cast<unsigned char>(name.front())))
			return false;

		return std::ranges::all_of(name, [](const unsigned char character) { return std::isalnum(character) || character == '_'; });
	}

	bool RecordsIndex(const Process& process, const uint64_t entry, const uint32_t index)
	{
		if (!PointerValidation::IsPlausiblePointer(entry))
			return false;

		const auto recordsAt = [&](const int indexOffset)
		{
			const auto recordedIndex = process.Read<uint32_t>(entry + indexOffset);

			return recordedIndex == index || recordedIndex == index << 1;
		};

		return recordsAt(0) || recordsAt(8);
	}

	bool DetectOffsetPool(const Process& process, const uint64_t gNames, NamePoolLayout& layout)
	{
		const uint64_t poolPointerAddress = gNames + layout.legacyChunksOffset;

		const auto poolBase = process.Read<uint64_t>(poolPointerAddress);
		const auto poolSize = process.Read<uint32_t>(poolPointerAddress + sizeof(uint64_t));

		if (!PointerValidation::IsPlausiblePointer(poolBase) || poolSize < minimumOffsetPoolSize || poolSize > maximumOffsetPoolSize)
			return false;

		std::vector<uint32_t> offsets(maximumHardcodedNames);

		if (!process.Read(gNames - sizeof(uint32_t) * offsets.size(), offsets.data(), sizeof(uint32_t) * offsets.size()))
			return false;

		for (int count = 2; count <= maximumHardcodedNames; count++)
		{
			const auto offset = offsets[offsets.size() - count];

			if (offset % sizeof(uint32_t) != 0 || offset > poolSize)
				return false;

			const uint64_t firstEntry = poolBase + offset;
			const uint64_t secondEntry = poolBase + offsets[offsets.size() - count + 1];

			if (offset == 0 || process.Read<uint32_t>(firstEntry) != 0 || process.Read<uint32_t>(secondEntry) != 2)
				continue;

			for (const int nameOffset : { 0x08, 0x0C, 0x10 })
			{
				if (!HasNoneAt(process, firstEntry, nameOffset) || !IsIdentifierAt(process, secondEntry, nameOffset))
					continue;

				layout.kind = NamePoolKind::LegacyOffsets;
				layout.legacyNameOffset = nameOffset;
				layout.legacyHardcodedNames = count;

				return true;
			}
		}

		return false;
	}

	bool IsFlatLegacyArray(const Process& process, const uint64_t arrayAddress, const uint64_t entries)
	{
		if (RecordsIndex(process, process.Read<uint64_t>(entries + 8ull * legacyElementsPerChunk), legacyElementsPerChunk))
			return true;

		const auto secondChunk = process.Read<uint64_t>(arrayAddress + 8);

		if (PointerValidation::IsPlausiblePointer(secondChunk) && RecordsIndex(process, process.Read<uint64_t>(secondChunk), legacyElementsPerChunk))
			return false;

		return true;
	}
}

std::optional<std::string> NamePoolDetection::ReadPoolEntry(const Process& process, const uint64_t entryAddress, const NamePoolLayout& layout, const int maxLength)
{
	const auto header = process.Read<uint16_t>(entryAddress + layout.entryHeaderOffset);
	const bool isWide = (header & 1) != 0;
	const int length = header >> layout.lengthShift;

	if (length < 1 || length > maxLength)
		return std::nullopt;

	const uint64_t textAddress = entryAddress + layout.entryHeaderOffset + 2;

	std::string text(static_cast<size_t>(length), '\0');

	if (isWide)
	{
		std::vector<char16_t> wideText(static_cast<size_t>(length));
		process.Read(textAddress, wideText.data(), wideText.size() * sizeof(char16_t));

		for (size_t index = 0; index < wideText.size(); index++)
		{
			if (wideText[index] < 0x20)
				return std::nullopt;

			text[index] = wideText[index] < 0x7F ? static_cast<char>(wideText[index]) : '?';
		}

		return text;
	}

	process.Read(textAddress, text.data(), text.size());

	const bool isPrintable = std::ranges::all_of(text, [](const unsigned char character) { return character >= 0x20 && character < 0x7F; });

	return isPrintable ? std::optional(text) : std::nullopt;
}

std::optional<std::string> NamePoolDetection::ResolvePoolName(const Process& process, const uint64_t gNames, const NamePoolLayout& layout, const uint32_t comparisonIndex)
{
	const uint32_t blockIndex = comparisonIndex >> layout.blockBits;
	const uint32_t slotIndex = comparisonIndex & ((1u << layout.blockBits) - 1);

	if (blockIndex >= 0x2000)
		return std::nullopt;

	const auto block = process.Read<uint64_t>(gNames + layout.blocksOffset + 8ull * blockIndex);
	if (!PointerValidation::IsPlausiblePointer(block))
		return std::nullopt;

	return ReadPoolEntry(process, block + static_cast<uint64_t>(slotIndex) * layout.entryStride, layout, 128);
}

std::vector<int> NamePoolDetection::FindValidatedStrides(const Process& process, const uint64_t firstBlock, const NamePoolLayout& layout)
{
	std::vector<int> strides;

	for (const int stride : { 1, 2, 4 })
	{
		bool foundByteProperty = false;
		bool foundIntProperty = false;

		for (int slotIndex = 1; slotIndex <= 20; slotIndex++)
		{
			const auto name = ReadPoolEntry(process, firstBlock + static_cast<uint64_t>(slotIndex) * stride, layout, 128);
			if (!name)
				continue;

			foundByteProperty |= EngineName::Equals(*name, "ByteProperty");
			foundIntProperty |= EngineName::Equals(*name, "IntProperty");
		}

		if (foundByteProperty && foundIntProperty)
			strides.push_back(stride);
	}

	return strides;
}

int NamePoolDetection::CountEntryNames(const Process& process, const uint64_t firstBlock, const NamePoolLayout& layout, const int stride)
{
	int count = 0;

	for (int slotIndex = 1; slotIndex <= 64; slotIndex++)
	{
		const auto name = ReadPoolEntry(process, firstBlock + static_cast<uint64_t>(slotIndex) * stride, layout, 128);

		if (name && name->size() >= 2)
			count++;
	}

	return count;
}

bool NamePoolDetection::DetectNamePool(const Process& process, const uint64_t gNames, NamePoolLayout& layout, std::vector<int>& validatedStrides)
{
	for (const int blocksOffset : { 0x00, 0x40, 0x10, 0x08, 0x18, 0x20 })
	{
		const auto firstBlock = process.Read<uint64_t>(gNames + blocksOffset);
		if (!PointerValidation::IsPlausiblePointer(firstBlock))
			continue;

		for (const int entryHeaderOffset : { 0, 4 })
		{
			for (const int lengthShift : { 6, 1 })
			{
				auto candidate = layout;
				candidate.blocksOffset = blocksOffset;
				candidate.entryHeaderOffset = entryHeaderOffset;
				candidate.lengthShift = lengthShift;

				const auto firstName = ReadPoolEntry(process, firstBlock, candidate, 8);
				if (!firstName || !firstName->starts_with("None"))
					continue;

				const auto strides = FindValidatedStrides(process, firstBlock, candidate);
				if (strides.empty())
					continue;

				int bestScore = -1;

				for (const int stride : strides)
				{
					const int score = CountEntryNames(process, firstBlock, candidate, stride);

					if (score > bestScore || (score == bestScore && stride == 2))
					{
						bestScore = score;
						candidate.entryStride = stride;
					}
				}

				candidate.kind = NamePoolKind::Pool;

				layout = candidate;
				validatedStrides = strides;

				return true;
			}
		}
	}

	return false;
}

bool NamePoolDetection::DetectLegacyNames(const Process& process, const uint64_t gNames, NamePoolLayout& layout)
{
	if (DetectOffsetPool(process, gNames, layout))
		return true;

	const uint64_t arrayAddress = gNames + layout.legacyChunksOffset;

	const auto entries = process.Read<uint64_t>(arrayAddress);
	const auto firstEntry = PointerValidation::IsPlausiblePointer(entries) ? process.Read<uint64_t>(entries) : 0;

	if (!PointerValidation::IsPlausiblePointer(firstEntry))
		return false;

	for (const int nameOffset : { 0x10, 0x0C })
	{
		if (!HasNoneAt(process, firstEntry, nameOffset))
			continue;

		layout.kind = IsFlatLegacyArray(process, arrayAddress, entries) ? NamePoolKind::LegacyFlat : NamePoolKind::LegacyChunked;
		layout.legacyNameOffset = nameOffset;

		return true;
	}

	const auto chunkFirstEntry = process.Read<uint64_t>(firstEntry);
	const auto chunkSecondEntry = process.Read<uint64_t>(firstEntry + 8);

	if (!PointerValidation::IsPlausiblePointer(chunkFirstEntry))
		return false;

	for (int nameOffset = 0x0C; nameOffset < 0x22; nameOffset += 2)
	{
		if (!HasNoneAt(process, chunkFirstEntry, nameOffset))
			continue;

		if (PointerValidation::IsPlausiblePointer(chunkSecondEntry) && !IsIdentifierAt(process, chunkSecondEntry, nameOffset))
			continue;

		layout.kind = NamePoolKind::LegacyChunkTable;
		layout.legacyNameOffset = nameOffset;

		return true;
	}

	return false;
}

void NamePoolDetection::RefineNamePool(const Process& process, const uint64_t gNames, NamePoolLayout& layout, const std::vector<int>& validatedStrides, const std::vector<uint32_t>& comparisonIndices)
{
	if (comparisonIndices.empty())
		return;

	const auto countResolved = [&](const NamePoolLayout& candidate)
	{ return static_cast<int>(std::ranges::count_if(comparisonIndices, [&](const uint32_t comparisonIndex) { return ResolvePoolName(process, gNames, candidate, comparisonIndex).has_value(); })); };

	const int currentScore = countResolved(layout);

	auto bestLayout = layout;
	int bestScore = currentScore;
	auto bestKey = std::tuple(currentScore, true, layout.entryStride == 2, layout.blockBits == 16);

	for (int blockBits = 10; blockBits <= 20; blockBits++)
	{
		for (const int stride : validatedStrides)
		{
			if (blockBits == layout.blockBits && stride == layout.entryStride)
				continue;

			auto candidate = layout;
			candidate.blockBits = blockBits;
			candidate.entryStride = stride;

			const int score = countResolved(candidate);
			const auto key = std::tuple(score, false, stride == 2, blockBits == 16);

			if (key > bestKey)
			{
				bestKey = key;
				bestLayout = candidate;
				bestScore = score;
			}
		}
	}

	const int sampleCount = static_cast<int>(comparisonIndices.size());

	if (bestScore < std::max(8, sampleCount / 4))
	{
		Logger::Log(LogLevel::Warning, "DETECTION", "Name pool block evidence is too weak (%d/%d names resolved); keeping %d block bits and stride %d", bestScore, sampleCount, layout.blockBits, layout.entryStride);
		return;
	}

	if (bestScore - currentScore < std::max(8, sampleCount / 10))
		return;

	layout = bestLayout;
}

std::vector<uint32_t> NamePoolDetection::ReadComparisonIndices(const Process& process, const std::vector<uint64_t>& objects, const int nameOffset)
{
	std::vector<uint32_t> comparisonIndices;

	for (const auto objectAddress : objects)
	{
		if (comparisonIndices.size() >= comparisonIndexSampleCount)
			break;

		const auto comparisonIndex = process.Read<uint32_t>(objectAddress + nameOffset);

		if (comparisonIndex > 0 && comparisonIndex <= 0x3FFFFFFF)
			comparisonIndices.push_back(comparisonIndex);
	}

	return comparisonIndices;
}
