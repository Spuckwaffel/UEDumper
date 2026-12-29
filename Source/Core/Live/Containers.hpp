#pragma once

#include "Core/Reflection/FieldType.hpp"
#include "Core/System/Process.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace Live
{
	class Layout;

	inline constexpr int maxArrayElements = 10'000'000;
	inline constexpr int maxContainerSlots = 16 * 1024 * 1024;
	inline constexpr int maxContainerElementSize = 2 * 1024 * 1024;
	inline constexpr int arrayHeaderSize = 16;
	inline constexpr int sparseHeaderSize = 56;

	struct ArrayHeader
	{
		uint64_t data = 0;
		int32_t count = 0;
		int32_t capacity = 0;

		[[nodiscard]] bool IsSane() const { return count >= 0 && capacity >= count && count <= maxArrayElements && capacity <= maxArrayElements && (capacity == 0 || data != 0); }
	};

	struct SparseHeader
	{
		ArrayHeader slots;
		uint64_t allocationFlags = 0;
		int32_t count = 0;
	};

	struct SparseLayout
	{
		int stride = 0;
		int valueOffset = 0;
	};

	[[nodiscard]] std::optional<ArrayHeader> ParseArrayHeader(std::span<const std::byte> bytes);

	[[nodiscard]] std::optional<ArrayHeader> ReadArrayHeader(const Process& process, uint64_t address);

	[[nodiscard]] std::optional<SparseHeader> ParseSparseHeader(std::span<const std::byte> bytes, uint64_t address);

	[[nodiscard]] std::optional<SparseHeader> ParseCompactHeader(std::span<const std::byte> bytes);

	[[nodiscard]] std::optional<SparseLayout> ComputeSparseLayout(const Layout& layout, const Reflection::FieldType& containerType);

	[[nodiscard]] int AllocationFlagsSize(int slotCount);

	[[nodiscard]] bool IsSlotAllocated(std::span<const std::byte> allocationFlags, int slotIndex);

	[[nodiscard]] std::string DecodeUtf16(std::span<const std::byte> bytes);
}
