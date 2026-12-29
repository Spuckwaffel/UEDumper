#include "Core/Live/Containers.hpp"

#include "Core/Base/TextHelpers.hpp"
#include "Core/Live/Layout.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace
{
	template <typename T>
	T Load(const std::span<const std::byte> bytes, const size_t offset)
	{
		T value{};
		std::memcpy(&value, bytes.data() + offset, sizeof(T));

		return value;
	}

	std::optional<int> Align(const int size, const int alignment)
	{
		if (alignment <= 0 || alignment > 64 || (alignment & (alignment - 1)) || size < 0)
			return std::nullopt;

		return (size + alignment - 1) & ~(alignment - 1);
	}
}

std::optional<Live::ArrayHeader> Live::ParseArrayHeader(const std::span<const std::byte> bytes)
{
	if (bytes.size() < arrayHeaderSize)
		return std::nullopt;

	const ArrayHeader header{ Load<uint64_t>(bytes, 0), Load<int32_t>(bytes, 8), Load<int32_t>(bytes, 12) };
	if (!header.IsSane())
		return std::nullopt;

	return header;
}

std::optional<Live::ArrayHeader> Live::ReadArrayHeader(const Process& process, const uint64_t address)
{
	if (!address)
		return std::nullopt;

	std::array<std::byte, arrayHeaderSize> bytes{};
	process.Read(address, bytes.data(), bytes.size());

	return ParseArrayHeader(bytes);
}

std::optional<Live::SparseHeader> Live::ParseSparseHeader(const std::span<const std::byte> bytes, const uint64_t address)
{
	if (bytes.size() < sparseHeaderSize || !address)
		return std::nullopt;

	const auto data = Load<uint64_t>(bytes, 0);
	const auto slotCount = Load<int32_t>(bytes, 8);
	const auto capacity = Load<int32_t>(bytes, 12);
	const auto secondaryFlags = Load<uint64_t>(bytes, 32);
	const auto bitCount = Load<int32_t>(bytes, 40);
	const auto maxBits = Load<int32_t>(bytes, 44);
	const auto firstFreeIndex = Load<int32_t>(bytes, 48);
	const auto freeCount = Load<int32_t>(bytes, 52);

	const bool slotsValid = slotCount >= 0 && capacity >= slotCount && capacity <= maxContainerSlots && (capacity == 0 || data != 0);
	const bool flagsValid = bitCount == slotCount && maxBits >= bitCount && maxBits <= maxContainerSlots && (secondaryFlags != 0 || maxBits <= 128);
	const bool freeListValid = freeCount >= 0 && freeCount <= slotCount && (freeCount ? firstFreeIndex >= 0 && firstFreeIndex < slotCount : firstFreeIndex == -1);

	if (!slotsValid || !flagsValid || !freeListValid)
		return std::nullopt;

	return SparseHeader{ { data, slotCount, capacity }, secondaryFlags ? secondaryFlags : address + 16, slotCount - freeCount };
}

std::optional<Live::SparseHeader> Live::ParseCompactHeader(const std::span<const std::byte> bytes)
{
	if (bytes.size() < static_cast<size_t>(Reflection::compactContainerSize))
		return std::nullopt;

	const ArrayHeader elements{ Load<uint64_t>(bytes, 0), Load<int32_t>(bytes, 8), Load<int32_t>(bytes, 12) };
	if (!elements.IsSane())
		return std::nullopt;

	return SparseHeader{ elements, 0, elements.count };
}

std::optional<Live::SparseLayout> Live::ComputeSparseLayout(const Layout& layout, const Reflection::FieldType& containerType)
{
	const bool isMap = containerType.kind == PropertyKind::MapProperty;
	const size_t argumentCount = isMap ? 2 : 1;
	const auto containerSize = layout.TypeSize(containerType);
	const bool isCompact = containerSize == Reflection::compactContainerSize;

	if ((!isCompact && containerSize != Reflection::sparseContainerSize) || containerType.subTypes.size() != argumentCount)
		return std::nullopt;

	const auto& keyType = containerType.subTypes[0];
	const auto keySize = layout.TypeSize(keyType);
	const auto keyAlignment = layout.TypeAlignment(keyType);

	if (keySize <= 0 || keySize > maxContainerElementSize || !Align(keySize, keyAlignment))
		return std::nullopt;

	auto elementSize = keySize;
	auto elementAlignment = keyAlignment;
	int valueOffset = 0;

	if (isMap)
	{
		const auto& valueType = containerType.subTypes[1];
		const auto valueSize = layout.TypeSize(valueType);
		const auto valueAlignment = layout.TypeAlignment(valueType);
		const auto alignedValueOffset = Align(keySize, valueAlignment);

		if (valueSize <= 0 || valueSize > maxContainerElementSize || !alignedValueOffset)
			return std::nullopt;

		valueOffset = *alignedValueOffset;
		elementSize = valueOffset + valueSize;
		elementAlignment = std::max(elementAlignment, valueAlignment);
	}

	const auto pairSize = Align(elementSize, elementAlignment);

	if (isCompact)
	{
		if (!pairSize || *pairSize > maxContainerElementSize)
			return std::nullopt;

		return SparseLayout{ *pairSize, valueOffset };
	}

	const auto hashOffset = pairSize ? Align(*pairSize, 4) : std::nullopt;
	const auto stride = hashOffset ? Align(std::max(*hashOffset + 8, 8), std::max(elementAlignment, 4)) : std::nullopt;

	if (!stride || *stride > maxContainerElementSize)
		return std::nullopt;

	return SparseLayout{ *stride, valueOffset };
}

int Live::AllocationFlagsSize(const int slotCount)
{
	return ((slotCount + 31) / 32) * 4;
}

bool Live::IsSlotAllocated(const std::span<const std::byte> allocationFlags, const int slotIndex)
{
	const auto wordOffset = static_cast<size_t>(slotIndex / 32) * 4;
	if (slotIndex < 0 || wordOffset + 4 > allocationFlags.size())
		return false;

	return (Load<uint32_t>(allocationFlags, wordOffset) >> (slotIndex % 32) & 1) != 0;
}

std::string Live::DecodeUtf16(const std::span<const std::byte> bytes)
{
	std::vector<char16_t> text(bytes.size() / sizeof(char16_t));
	std::memcpy(text.data(), bytes.data(), text.size() * sizeof(char16_t));

	const auto terminator = std::ranges::find(text, u'\0');
	const auto length = static_cast<size_t>(terminator - text.begin());

	std::string output;
	output.reserve(length);

	for (size_t index = 0; index < length; index++)
	{
		const char32_t unit = text[index];

		if (unit >= 0xD800 && unit <= 0xDBFF && index + 1 < length && text[index + 1] >= 0xDC00 && text[index + 1] <= 0xDFFF)
		{
			TextHelpers::AppendUtf8(output, 0x10000 + ((unit - 0xD800) << 10) + (static_cast<char32_t>(text[index + 1]) - 0xDC00));
			index++;
			continue;
		}

		TextHelpers::AppendUtf8(output, unit >= 0xD800 && unit <= 0xDFFF ? char32_t{ 0xFFFD } : unit);
	}

	return output;
}
