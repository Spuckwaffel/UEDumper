#pragma once

#include "Core/Engine/Decryption.hpp"
#include "Core/ObjectArray/ObjectArrayLayout.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace ObjectArrayDetection
{
	constexpr size_t itemSampleSize = 128 * 40;

	bool HasImageVtable(const Process& process, uint64_t objectAddress);

	bool DetectChunkedHeader(const Process& process, uint64_t gObjects, ObjectArrayLayout& layout, const Decryption* decryption = nullptr);

	bool DetectInlineChunks(const Process& process, uint64_t gObjects, ObjectArrayLayout& layout, const Decryption* decryption = nullptr);

	bool DetectFlatHeader(const Process& process, uint64_t gObjects, ObjectArrayLayout& layout, const Decryption* decryption = nullptr);

	std::vector<uint64_t> ReadItemPointers(const Process& process, uint64_t firstItems);

	bool DetectItemLayout(const Process& process, uint64_t firstItems, ObjectArrayLayout& layout, const Decryption* decryption = nullptr);

	std::optional<uint64_t> DetectArrayHeader(const Process& process, uint64_t gObjects, ObjectArrayLayout& layout, const Decryption* decryption = nullptr);

	bool DetectObjectArray(const Process& process, uint64_t gObjects, ObjectArrayLayout& layout, const Decryption* decryption = nullptr);

	bool HoldsObjects(const Process& process, uint64_t gObjects, const ObjectArrayLayout& layout, const Decryption* decryption = nullptr);

	std::vector<uint64_t> SampleObjects(const Process& process, uint64_t gObjects, const ObjectArrayLayout& layout, const Decryption* decryption = nullptr);
}
