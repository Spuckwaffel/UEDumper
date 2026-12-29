#include "Core/ObjectArray/ObjectArray.hpp"

#include <algorithm>
#include <cstring>
#include <format>

namespace
{
	constexpr int32_t minimumPlausibleObjects = 100;
	constexpr int32_t maximumPlausibleObjects = 50000000;
}

ObjectArray::ObjectArray(const Process& process, const ObjectArrayLayout& layout, const Decryption* decryption) : process(&process), decryption(decryption), layout(layout) {}

std::expected<ObjectArray, std::string> ObjectArray::Read(const Process& process, const uint64_t address, const ObjectArrayLayout& layout, const Decryption* decryption)
{
	if (!address)
		return std::unexpected("The GObjects address isn't set.");

	ObjectArray array(process, layout, decryption);
	array.address = address;

	const auto readCount = [&](const DecryptionPoint point, const int offset)
	{
		const uint64_t countAddress = address + offset;
		const auto count = static_cast<uint32_t>(process.Read<int32_t>(countAddress));

		return static_cast<int32_t>(array.Decrypt(point, count, countAddress));
	};

	array.objects = ListAddress(process, address, layout);

	if (!layout.inlineChunks)
		array.objects = array.Decrypt(DecryptionPoint::GObjectsObjects, array.objects, address + layout.objectsOffset);

	array.numElements = readCount(DecryptionPoint::GObjectsNumElements, layout.numElementsOffset);

	if (!array.objects)
		return std::unexpected(std::format("GObjects at 0x{:X} has no object list. The GObjects offset is probably wrong.", address));

	if (array.numElements < minimumPlausibleObjects || array.numElements > maximumPlausibleObjects)
	{
		return std::unexpected(std::format("GObjects at 0x{:X} claims {} objects. The GObjects offset or the object array layout is probably wrong.", address, array.numElements));
	}

	return array;
}

void ObjectArray::Refresh()
{
	const auto current = Read(*process, address, layout, decryption);
	if (!current)
		return;

	objects = current->objects;
	numElements = current->numElements;
}

uint64_t ObjectArray::ListAddress(const Process& process, const uint64_t address, const ObjectArrayLayout& layout)
{
	if (layout.inlineChunks)
		return address + layout.objectsOffset;

	return process.Read<uint64_t>(address + layout.objectsOffset) ^ layout.pointerXorKey;
}

uint64_t ObjectArray::DecodeItem(const uint8_t* item, const ObjectArrayLayout& layout)
{
	if (layout.packedItems)
	{
		uint64_t flagsAndReferenceCount = 0;
		uint32_t objectPointerLow = 0;

		std::memcpy(&flagsAndReferenceCount, item, sizeof(flagsAndReferenceCount));
		std::memcpy(&objectPointerLow, item + 8, sizeof(objectPointerLow));

		const uint64_t objectPointerHigh = (flagsAndReferenceCount >> 32) & 0x1FFF;

		return objectPointerHigh << 35 | static_cast<uint64_t>(objectPointerLow) << 3;
	}

	uint64_t objectPointer = 0;
	std::memcpy(&objectPointer, item + layout.objectPointerOffset, sizeof(objectPointer));

	return objectPointer;
}

uint64_t ObjectArray::Decrypt(const DecryptionPoint point, const uint64_t value, const uint64_t valueAddress) const
{
	return decryption ? decryption->Apply(point, value, valueAddress) : value;
}

uint64_t ObjectArray::ItemAddress(const int32_t index) const
{
	const auto itemAddress = DefaultItemAddress(index);

	return Decrypt(DecryptionPoint::GObjectsItemAddress, itemAddress, static_cast<uint64_t>(index));
}

uint64_t ObjectArray::DefaultItemAddress(const int32_t index) const
{
	if (!layout.chunked)
		return objects + static_cast<uint64_t>(index) * layout.itemStride;

	const int32_t chunkIndex = index / layout.elementsPerChunk;
	const int32_t withinChunkIndex = index % layout.elementsPerChunk;

	const uint64_t chunkPointerAddress = objects + 8ull * chunkIndex;
	const auto chunk = Decrypt(DecryptionPoint::GObjectsChunk, process->Read<uint64_t>(chunkPointerAddress), chunkPointerAddress);
	if (!chunk)
		return 0;

	return chunk + layout.chunkPadding + static_cast<uint64_t>(withinChunkIndex) * layout.itemStride;
}

uint64_t ObjectArray::ObjectAddress(const int32_t index) const
{
	if (index < 0 || index >= numElements)
		return 0;

	const uint64_t item = ItemAddress(index);
	if (!item)
		return 0;

	std::vector<uint8_t> itemBytes(static_cast<size_t>(layout.itemStride));
	process->Read(item, itemBytes.data(), itemBytes.size());

	return Decrypt(DecryptionPoint::GObjectsItem, DecodeItem(itemBytes.data(), layout), item);
}

std::vector<uint64_t> ObjectArray::ReadAllObjectAddresses() const
{
	if (decryption && decryption->HasHook(DecryptionPoint::GObjectsItemAddress))
	{
		std::vector<uint64_t> objectAddresses(static_cast<size_t>(numElements));

		for (int32_t index = 0; index < numElements; index++)
			objectAddresses[index] = ObjectAddress(index);

		return objectAddresses;
	}

	const auto itemStride = static_cast<size_t>(layout.itemStride);

	std::vector<uint8_t> items(static_cast<size_t>(numElements) * itemStride);
	std::vector<uint64_t> itemAddresses(decryption ? static_cast<size_t>(numElements) : 0);

	if (!layout.chunked)
	{
		process->Read(objects, items.data(), items.size());

		for (size_t index = 0; index < itemAddresses.size(); index++)
			itemAddresses[index] = objects + index * itemStride;
	}
	else
	{
		const int32_t chunkCount = (numElements + layout.elementsPerChunk - 1) / layout.elementsPerChunk;

		std::vector<uint64_t> chunks(static_cast<size_t>(chunkCount));
		process->Read(objects, chunks.data(), chunks.size() * sizeof(uint64_t));

		for (int32_t chunkIndex = 0; chunkIndex < chunkCount; chunkIndex++)
		{
			const int32_t firstIndex = chunkIndex * layout.elementsPerChunk;
			const int32_t itemCount = std::min(layout.elementsPerChunk, numElements - firstIndex);

			const auto chunk = Decrypt(DecryptionPoint::GObjectsChunk, chunks[chunkIndex], objects + 8ull * chunkIndex);
			if (!chunk)
				continue;

			const uint64_t firstItem = chunk + layout.chunkPadding;

			process->Read(firstItem, items.data() + firstIndex * itemStride, itemCount * itemStride);

			if (!decryption)
				continue;

			for (int32_t offset = 0; offset < itemCount; offset++)
				itemAddresses[firstIndex + offset] = firstItem + offset * itemStride;
		}
	}

	std::vector<uint64_t> objectAddresses(static_cast<size_t>(numElements));

	for (int32_t index = 0; index < numElements; index++)
	{
		const auto objectAddress = DecodeItem(items.data() + index * itemStride, layout);

		objectAddresses[index] = decryption ? decryption->Apply(DecryptionPoint::GObjectsItem, objectAddress, itemAddresses[index]) : objectAddress;
	}

	return objectAddresses;
}
