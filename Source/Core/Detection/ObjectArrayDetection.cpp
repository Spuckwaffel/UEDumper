#include "Core/Detection/ObjectArrayDetection.hpp"

#include "Core/Base/Logger.hpp"
#include "Core/Detection/PointerValidation.hpp"
#include "Core/ObjectArray/ObjectArray.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <iterator>
#include <optional>
#include <span>
#include <tuple>
#include <utility>

namespace
{
	constexpr int itemSampleCount = 128;
	constexpr int objectSampleCount = 2048;
	constexpr size_t sampledObjectSize = 0x40;
	constexpr int maxObjectCount = 5000000;
	constexpr int flatSampleCount = 24;
	constexpr int maxChunkCount = 2048;
	constexpr int minimumObjectCount = 100;
	constexpr int minimumObjectHits = 4;
	constexpr int shiftedHeaderSize = 0x80;

	bool IsChunkSize(const int32_t elementsPerChunk)
	{
		return elementsPerChunk >= 0x400 && elementsPerChunk <= 0x100000 && elementsPerChunk % 0x400 == 0;
	}

	int32_t ChunksFor(const int32_t numElements, const int32_t elementsPerChunk)
	{
		return static_cast<int32_t>((static_cast<int64_t>(numElements) + elementsPerChunk - 1) / elementsPerChunk);
	}

	uint64_t Decrypt(const Decryption* decryption, const DecryptionPoint point, const uint64_t value, const uint64_t address)
	{
		return decryption ? decryption->Apply(point, value, address) : value;
	}

	int32_t ReadCount(const Process& process, const uint64_t address, const DecryptionPoint point, const Decryption* decryption)
	{
		const auto count = static_cast<uint32_t>(process.Read<int32_t>(address));

		return static_cast<int32_t>(Decrypt(decryption, point, count, address));
	}

	uint64_t ReadObjectList(const Process& process, const uint64_t gObjects, const ObjectArrayLayout& layout, const Decryption* decryption)
	{
		const auto objects = ObjectArray::ListAddress(process, gObjects, layout);

		return layout.inlineChunks ? objects : Decrypt(decryption, DecryptionPoint::GObjectsObjects, objects, gObjects + layout.objectsOffset);
	}

	uint64_t ReadFirstChunk(const Process& process, const uint64_t objectsAddress, const Decryption* decryption)
	{
		if (!PointerValidation::IsPlausiblePointer(objectsAddress))
			return 0;

		const auto chunk = process.Read<uint64_t>(objectsAddress);

		return Decrypt(decryption, DecryptionPoint::GObjectsChunk, chunk, objectsAddress);
	}

	struct CountOffsets
	{
		int32_t numElements = 0;
		int numElementsOffset = 0;
		int maxElementsOffset = 0;
		int numChunksOffset = 0;
		int maxChunksOffset = 0;
		int elementsPerChunk = 0;

		[[nodiscard]] bool Overlaps(const int objectsOffset) const
		{
			const std::array<int, 4> offsets{ numElementsOffset, maxElementsOffset, numChunksOffset, maxChunksOffset };

			return std::ranges::any_of(offsets, [objectsOffset](const int offset) { return offset >= objectsOffset && offset < objectsOffset + 8; });
		}
	};

	constexpr int countSize = sizeof(int32_t);
	constexpr int shiftedCountSlots = shiftedHeaderSize / countSize;

	struct ShiftedHeaderCounts
	{
		std::array<int32_t, shiftedCountSlots> maxChunks{};
		std::array<int32_t, shiftedCountSlots> numElements{};
		std::array<int32_t, shiftedCountSlots> maxElements{};
		std::array<int32_t, shiftedCountSlots> numChunks{};
	};

	ShiftedHeaderCounts ReadShiftedHeaderCounts(const Process& process, const uint64_t gObjects, const Decryption* decryption)
	{
		std::array<int32_t, shiftedCountSlots> rawCounts{};
		process.Read(gObjects, rawCounts.data(), sizeof(rawCounts));

		ShiftedHeaderCounts counts;

		for (int slot = 0; slot < shiftedCountSlots; slot++)
		{
			const uint64_t address = gObjects + static_cast<uint64_t>(slot) * countSize;
			const auto value = static_cast<uint32_t>(rawCounts[slot]);

			counts.numElements[slot] = static_cast<int32_t>(Decrypt(decryption, DecryptionPoint::GObjectsNumElements, value, address));
			counts.maxElements[slot] = static_cast<int32_t>(Decrypt(decryption, DecryptionPoint::GObjectsMaxElements, value, address));
			counts.numChunks[slot] = static_cast<int32_t>(Decrypt(decryption, DecryptionPoint::GObjectsNumChunks, value, address));
			counts.maxChunks[slot] = static_cast<int32_t>(Decrypt(decryption, DecryptionPoint::GObjectsMaxChunks, value, address));
		}

		return counts;
	}

	std::vector<CountOffsets> FindCountOffsets(const Process& process, const uint64_t gObjects, const ObjectArrayLayout& layout, const Decryption* decryption)
	{
		const auto counts = ReadShiftedHeaderCounts(process, gObjects, decryption);

		std::vector<CountOffsets> found;

		for (int maxChunksSlot = 0; maxChunksSlot < shiftedCountSlots; maxChunksSlot++)
		{
			const auto maxChunks = counts.maxChunks[maxChunksSlot];

			if (maxChunks <= 0 || maxChunks > maxChunkCount)
				continue;

			for (int maxElementsSlot = 0; maxElementsSlot < shiftedCountSlots; maxElementsSlot++)
			{
				const auto maxElements = counts.maxElements[maxElementsSlot];

				if (maxElementsSlot == maxChunksSlot || maxElements <= 0 || maxElements % maxChunks != 0)
					continue;

				const int32_t elementsPerChunk = maxElements / maxChunks;

				if (!IsChunkSize(elementsPerChunk))
					continue;

				for (int numElementsSlot = 0; numElementsSlot < shiftedCountSlots; numElementsSlot++)
				{
					const auto numElements = counts.numElements[numElementsSlot];

					if (numElementsSlot == maxElementsSlot || numElements < minimumObjectCount || numElements > std::min(maxElements, maxObjectCount))
						continue;

					const auto chunkCount = ChunksFor(numElements, elementsPerChunk);

					for (int numChunksSlot = 0; numChunksSlot < shiftedCountSlots; numChunksSlot++)
					{
						if (numChunksSlot == maxChunksSlot || counts.numChunks[numChunksSlot] != chunkCount)
							continue;

						found.push_back({ numElements, numElementsSlot * countSize, maxElementsSlot * countSize, numChunksSlot * countSize, maxChunksSlot * countSize, elementsPerChunk });
					}
				}
			}
		}

		if (decryption && decryption->HasHook(DecryptionPoint::GObjectsNumElements))
		{
			for (int slot = 0; slot < shiftedCountSlots; slot++)
			{
				const auto numElements = counts.numElements[slot];
				const int offset = slot * countSize;

				if (numElements >= minimumObjectCount && numElements <= maxObjectCount)
					found.push_back({ numElements, offset, offset, offset, offset, layout.elementsPerChunk });
			}
		}

		std::ranges::stable_sort(found, std::ranges::greater{}, &CountOffsets::numElements);

		return found;
	}

	bool AreChunksUsed(const Process& process, const uint64_t objectsAddress, const CountOffsets& counts, const Decryption* decryption)
	{
		const int32_t chunkCount = ChunksFor(counts.numElements, counts.elementsPerChunk);

		for (int32_t chunkIndex = 0; chunkIndex < chunkCount; chunkIndex++)
		{
			if (!PointerValidation::IsPlausiblePointer(ReadFirstChunk(process, objectsAddress + static_cast<uint64_t>(chunkIndex) * sizeof(uint64_t), decryption)))
				return false;
		}

		return true;
	}

	std::optional<ObjectArrayLayout> DetectShiftedHeader(const Process& process, const uint64_t gObjects, const ObjectArrayLayout& layout, const Decryption* decryption)
	{
		const auto countOffsets = FindCountOffsets(process, gObjects, layout, decryption);

		if (countOffsets.empty())
			return std::nullopt;

		for (int objectsOffset = 0; objectsOffset < shiftedHeaderSize; objectsOffset += sizeof(uint64_t))
		{
			auto candidate = layout;
			candidate.chunked = true;
			candidate.inlineChunks = false;
			candidate.objectsOffset = objectsOffset;

			const auto objectsAddress = ReadObjectList(process, gObjects, candidate, decryption);
			const auto firstChunk = ReadFirstChunk(process, objectsAddress, decryption);

			if (!PointerValidation::IsPlausiblePointer(firstChunk) || !ObjectArrayDetection::DetectItemLayout(process, firstChunk + candidate.chunkPadding, candidate, decryption))
				continue;

			for (const auto& counts : countOffsets)
			{
				if (counts.Overlaps(objectsOffset) || !AreChunksUsed(process, objectsAddress, counts, decryption))
					continue;

				candidate.numElementsOffset = counts.numElementsOffset;
				candidate.maxElementsOffset = counts.maxElementsOffset;
				candidate.numChunksOffset = counts.numChunksOffset;
				candidate.maxChunksOffset = counts.maxChunksOffset;
				candidate.elementsPerChunk = counts.elementsPerChunk;

				if (!ObjectArrayDetection::HoldsObjects(process, gObjects, candidate, decryption))
					continue;

				Logger::Log(LogLevel::Info, "DETECTION", "The object array header is not the engine's: Objects +0x%X, NumElements +0x%X, MaxElements +0x%X, NumChunks +0x%X, MaxChunks +0x%X", candidate.objectsOffset,
					candidate.numElementsOffset, candidate.maxElementsOffset, candidate.numChunksOffset, candidate.maxChunksOffset);

				return candidate;
			}
		}

		return std::nullopt;
	}
}

bool ObjectArrayDetection::HasImageVtable(const Process& process, const uint64_t objectAddress)
{
	if (!PointerValidation::IsPlausiblePointer(objectAddress))
		return false;

	const auto vtable = process.Read<uint64_t>(objectAddress);

	return process.MainModule().size ? process.IsInsideGameModule(vtable) : PointerValidation::IsPlausiblePointer(vtable);
}

bool ObjectArrayDetection::DetectChunkedHeader(const Process& process, const uint64_t gObjects, ObjectArrayLayout& layout, const Decryption* decryption)
{
	std::array<uint8_t, 0x40> header{};
	process.Read(gObjects, header.data(), header.size());

	const auto readCount = [&](const int offset)
	{
		int32_t value = 0;
		std::memcpy(&value, header.data() + offset, sizeof(value));

		return value;
	};

	const auto decryptCount = [&](const DecryptionPoint point, const int offset) { return static_cast<int32_t>(Decrypt(decryption, point, static_cast<uint32_t>(readCount(offset)), gObjects + offset)); };

	constexpr std::array<std::pair<int, int>, 5> countOffsets{ {
		{ 0x08, 0x10 },
		{ 0x0C, 0x14 },
		{ 0x14, 0x1C },
		{ 0x14, 0x18 },
		{ 0x1C, 0x0C },
	} };

	for (const auto& [numElementsOffset, numChunksOffset] : countOffsets)
	{
		const int32_t numElements = decryptCount(DecryptionPoint::GObjectsNumElements, numElementsOffset);
		const int32_t numChunks = decryptCount(DecryptionPoint::GObjectsNumChunks, numChunksOffset);

		if (numElements <= 0 || numElements > maxObjectCount || numChunks <= 0 || numChunks > 2048)
			continue;

		for (const int maxElementsOffset : { numElementsOffset - 4, numElementsOffset + 4 })
		{
			for (const int maxChunksOffset : { numChunksOffset - 4, numChunksOffset + 4 })
			{
				const int32_t maxElements = decryptCount(DecryptionPoint::GObjectsMaxElements, maxElementsOffset);
				const int32_t maxChunks = decryptCount(DecryptionPoint::GObjectsMaxChunks, maxChunksOffset);

				if (maxChunks < numChunks || maxElements < numElements || maxElements % maxChunks != 0)
					continue;

				const int32_t elementsPerChunk = maxElements / maxChunks;

				if (!IsChunkSize(elementsPerChunk) || static_cast<int64_t>(numChunks) * elementsPerChunk < numElements)
					continue;

				layout.chunked = true;
				layout.inlineChunks = false;
				layout.objectsOffset = 0;
				layout.numElementsOffset = numElementsOffset;
				layout.maxElementsOffset = maxElementsOffset;
				layout.numChunksOffset = numChunksOffset;
				layout.maxChunksOffset = maxChunksOffset;
				layout.elementsPerChunk = elementsPerChunk;

				return true;
			}
		}
	}

	return false;
}

bool ObjectArrayDetection::DetectInlineChunks(const Process& process, const uint64_t gObjects, ObjectArrayLayout& layout, const Decryption* decryption)
{
	constexpr int inlineChunkCount = 512;
	constexpr int inlineElementsPerChunk = 0x4000;
	constexpr int numElementsOffset = inlineChunkCount * 8;
	constexpr int numChunksOffset = numElementsOffset + 4;

	const auto numElements = ReadCount(process, gObjects + numElementsOffset, DecryptionPoint::GObjectsNumElements, decryption);
	const auto numChunks = ReadCount(process, gObjects + numChunksOffset, DecryptionPoint::GObjectsNumChunks, decryption);

	if (numElements <= 0 || numElements > inlineChunkCount * inlineElementsPerChunk)
		return false;

	if (numChunks != (numElements + inlineElementsPerChunk - 1) / inlineElementsPerChunk)
		return false;

	std::array<uint64_t, inlineChunkCount> chunks{};
	process.Read(gObjects, chunks.data(), chunks.size() * sizeof(uint64_t));

	const auto usedChunks = std::span(chunks).first(static_cast<size_t>(numChunks));

	if (!std::ranges::all_of(usedChunks, PointerValidation::IsPlausiblePointer))
		return false;

	if (numChunks < inlineChunkCount && chunks[static_cast<size_t>(numChunks)] != 0)
		return false;

	layout.chunked = true;
	layout.inlineChunks = true;
	layout.objectsOffset = 0;
	layout.numElementsOffset = numElementsOffset;
	layout.maxElementsOffset = numElementsOffset;
	layout.numChunksOffset = numChunksOffset;
	layout.maxChunksOffset = numChunksOffset;
	layout.elementsPerChunk = inlineElementsPerChunk;

	return true;
}

bool ObjectArrayDetection::DetectFlatHeader(const Process& process, const uint64_t gObjects, ObjectArrayLayout& layout, const Decryption* decryption)
{
	struct FlatHeader
	{
		int numElementsOffset = 0;
		int maxElementsOffset = 0;
		int objectsOffset = 0;
	};

	constexpr std::array<FlatHeader, 4> flatHeaders{ {
		{ 0x0C, 0x08, 0x00 },
		{ 0x08, 0x0C, 0x00 },
		{ 0x04, 0x00, 0x1C },
		{ -0x04, -0x08, 0x00 },
	} };

	std::optional<std::pair<int, FlatHeader>> best;

	for (const auto& header : flatHeaders)
	{
		const auto numElements = ReadCount(process, gObjects + header.numElementsOffset, DecryptionPoint::GObjectsNumElements, decryption);
		const auto maxElements = ReadCount(process, gObjects + header.maxElementsOffset, DecryptionPoint::GObjectsMaxElements, decryption);

		if (numElements <= 0 || numElements > maxObjectCount || maxElements <= 0 || maxElements > maxObjectCount || numElements > maxElements)
			continue;

		const uint64_t itemsAddress = gObjects + header.objectsOffset;
		const auto items = Decrypt(decryption, DecryptionPoint::GObjectsObjects, process.Read<uint64_t>(itemsAddress) ^ layout.pointerXorKey, itemsAddress);
		if (!PointerValidation::IsPlausiblePointer(items))
			continue;

		std::array<uint64_t, flatSampleCount * 3> samples{};
		process.Read(items, samples.data(), samples.size() * sizeof(uint64_t));

		const int sampledItems = std::min(numElements, flatSampleCount);
		int validPointers = 0;

		for (int index = 0; index < sampledItems; index++)
		{
			if (PointerValidation::IsPlausiblePointer(samples[static_cast<size_t>(index) * 3]))
				validPointers++;
		}

		if (!best || validPointers > best->first)
			best = std::pair(validPointers, header);
	}

	if (!best)
		return false;

	layout.chunked = false;
	layout.inlineChunks = false;
	layout.objectsOffset = best->second.objectsOffset;
	layout.maxElementsOffset = best->second.maxElementsOffset;
	layout.numElementsOffset = best->second.numElementsOffset;

	return true;
}

std::vector<uint64_t> ObjectArrayDetection::ReadItemPointers(const Process& process, const uint64_t firstItems)
{
	std::vector<uint64_t> values(itemSampleSize / sizeof(uint64_t));
	process.Read(firstItems, values.data(), itemSampleSize);

	std::erase_if(values, [&process](const uint64_t value) { return !PointerValidation::IsPlausiblePointer(value) || process.IsInsideGameModule(value); });

	return values;
}

bool ObjectArrayDetection::DetectItemLayout(const Process& process, const uint64_t firstItems, ObjectArrayLayout& layout, const Decryption* decryption)
{
	process.Prefetch(ReadItemPointers(process, firstItems), sizeof(uint64_t));

	std::vector<uint8_t> items(itemSampleSize);
	process.Read(firstItems, items.data(), items.size());

	const auto pointerAt = [&](const size_t byteOffset)
	{
		uint64_t value = 0;
		std::memcpy(&value, items.data() + byteOffset, sizeof(value));

		return value;
	};

	struct Candidate
	{
		int vtableHits = 0;
		int validRun = 0;
		int stride = 0;
		int objectOffset = 0;
		bool packed = false;
	};

	std::optional<Candidate> best;

	for (const int stride : { 8, 16, 20, 24, 32, 40 })
	{
		for (const int objectOffset : { 0, 8, 16 })
		{
			if (objectOffset + 8 > stride)
				continue;

			Candidate candidate{ 0, 0, stride, objectOffset };

			for (int index = 0; index < itemSampleCount; index++)
			{
				const auto itemOffset = static_cast<size_t>(index) * stride;
				const auto objectAddress = Decrypt(decryption, DecryptionPoint::GObjectsItem, pointerAt(itemOffset + objectOffset), firstItems + itemOffset);
				const bool isObjectSlot = objectAddress == 0 || (PointerValidation::IsPlausiblePointer(objectAddress) && !process.IsInsideGameModule(objectAddress));

				if (!isObjectSlot)
					break;

				candidate.validRun++;

				if (HasImageVtable(process, objectAddress))
					candidate.vtableHits++;
			}

			if (!best || std::tie(candidate.vtableHits, candidate.validRun) > std::tie(best->vtableHits, best->validRun))
				best = candidate;
		}
	}

	auto packedLayout = layout;
	packedLayout.packedItems = true;

	for (const int stride : { 24, 32, 40 })
	{
		packedLayout.itemStride = stride;

		int packedHits = 0;

		for (int index = 0; index < itemSampleCount; index++)
		{
			const auto itemOffset = static_cast<size_t>(index) * stride;

			if (HasImageVtable(process, ObjectArray::DecodeItem(items.data() + itemOffset, packedLayout)))
				packedHits++;
		}

		if (packedHits >= 4 && (!best || packedHits > best->vtableHits))
			best = Candidate{ packedHits, itemSampleCount, stride, 8, true };
	}

	if (!best || best->validRun < 4)
		return false;

	layout.itemStride = best->stride;
	layout.objectPointerOffset = best->objectOffset;
	layout.packedItems = best->packed;

	return true;
}

std::optional<uint64_t> ObjectArrayDetection::DetectArrayHeader(const Process& process, const uint64_t gObjects, ObjectArrayLayout& layout, const Decryption* decryption)
{
	const auto objectsAddress = Decrypt(decryption, DecryptionPoint::GObjectsObjects, process.Read<uint64_t>(gObjects) ^ layout.pointerXorKey, gObjects);
	const auto firstChunk = PointerValidation::IsPlausiblePointer(objectsAddress) ? Decrypt(decryption, DecryptionPoint::GObjectsChunk, process.Read<uint64_t>(objectsAddress), objectsAddress) : 0;

	if (DetectInlineChunks(process, gObjects, layout, decryption))
		return objectsAddress;

	if (PointerValidation::IsPlausiblePointer(firstChunk) && DetectChunkedHeader(process, gObjects, layout, decryption))
		return firstChunk + layout.chunkPadding;

	if (DetectFlatHeader(process, gObjects, layout, decryption))
		return ReadObjectList(process, gObjects, layout, decryption);

	return std::nullopt;
}

bool ObjectArrayDetection::DetectObjectArray(const Process& process, const uint64_t gObjects, ObjectArrayLayout& layout, const Decryption* decryption)
{
	auto candidate = layout;

	const auto firstItems = DetectArrayHeader(process, gObjects, candidate, decryption);
	const bool itemsDetected = firstItems && DetectItemLayout(process, *firstItems, candidate, decryption);

	if (itemsDetected && HoldsObjects(process, gObjects, candidate, decryption))
	{
		layout = candidate;
		return true;
	}

	if (const auto shifted = DetectShiftedHeader(process, gObjects, layout, decryption))
	{
		layout = *shifted;
		return true;
	}

	if (!firstItems)
		return false;

	if (itemsDetected)
		Logger::Log(LogLevel::Warning, "DETECTION", "The object array layout couldn't be confirmed: no real objects were read through it");

	if (!itemsDetected)
	{
		Logger::Log(LogLevel::Warning, "DETECTION", "Could not detect the FUObjectItem layout; keeping stride 0x%X with UObject* at +0x%X", candidate.itemStride, candidate.objectPointerOffset);
	}

	layout = candidate;
	return true;
}

bool ObjectArrayDetection::HoldsObjects(const Process& process, const uint64_t gObjects, const ObjectArrayLayout& layout, const Decryption* decryption)
{
	const auto objects = SampleObjects(process, gObjects, layout, decryption);

	const auto objectHits = std::ranges::count_if(objects, [&process](const uint64_t objectAddress) { return HasImageVtable(process, objectAddress); });

	return objectHits >= minimumObjectHits && objectHits * 2 >= std::ssize(objects);
}

std::vector<uint64_t> ObjectArrayDetection::SampleObjects(const Process& process, const uint64_t gObjects, const ObjectArrayLayout& layout, const Decryption* decryption)
{
	const auto numElements = ReadCount(process, gObjects + layout.numElementsOffset, DecryptionPoint::GObjectsNumElements, decryption);
	const auto objectsAddress = ReadObjectList(process, gObjects, layout, decryption);

	if (numElements <= 0 || numElements > maxObjectCount || !PointerValidation::IsPlausiblePointer(objectsAddress) || layout.elementsPerChunk <= 0)
		return {};

	std::vector<uint64_t> chunks;

	if (layout.chunked)
	{
		chunks.resize(static_cast<size_t>((numElements + layout.elementsPerChunk - 1) / layout.elementsPerChunk));
		process.Read(objectsAddress, chunks.data(), chunks.size() * sizeof(uint64_t));
	}

	const int sampleCount = std::min(numElements, objectSampleCount);
	const size_t itemReadSize = std::max<size_t>({ static_cast<size_t>(layout.itemStride), static_cast<size_t>(layout.objectPointerOffset) + 8, 12 });

	std::vector<uint64_t> itemAddresses;
	itemAddresses.reserve(static_cast<size_t>(sampleCount));

	for (int sample = 0; sample < sampleCount; sample++)
	{
		const int64_t index = static_cast<int64_t>(sample) * numElements / sampleCount;

		uint64_t itemAddress = objectsAddress + static_cast<uint64_t>(index) * layout.itemStride;

		if (layout.chunked)
		{
			const auto chunkIndex = static_cast<size_t>(index / layout.elementsPerChunk);
			const auto chunkPointerAddress = objectsAddress + chunkIndex * sizeof(uint64_t);
			const auto chunk = Decrypt(decryption, DecryptionPoint::GObjectsChunk, chunks[chunkIndex], chunkPointerAddress);
			if (!PointerValidation::IsPlausiblePointer(chunk))
				continue;

			itemAddress = chunk + layout.chunkPadding + static_cast<uint64_t>(index % layout.elementsPerChunk) * layout.itemStride;
		}

		itemAddresses.push_back(itemAddress);
	}

	process.Prefetch(itemAddresses, itemReadSize);

	std::vector<uint8_t> item(itemReadSize);

	std::vector<uint64_t> objects;
	objects.reserve(itemAddresses.size());

	for (const uint64_t itemAddress : itemAddresses)
	{
		process.Read(itemAddress, item.data(), item.size());

		const auto objectAddress = Decrypt(decryption, DecryptionPoint::GObjectsItem, ObjectArray::DecodeItem(item.data(), layout), itemAddress);

		if (PointerValidation::IsPlausiblePointer(objectAddress))
			objects.push_back(objectAddress);
	}

	process.Prefetch(objects, sampledObjectSize);

	return objects;
}
