#pragma once

#include "Core/NamePool/NamePoolLayout.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace NamePoolDetection
{
	std::optional<std::string> ReadPoolEntry(const Process& process, uint64_t entryAddress, const NamePoolLayout& layout, int maxLength);

	std::optional<std::string> ResolvePoolName(const Process& process, uint64_t gNames, const NamePoolLayout& layout, uint32_t comparisonIndex);

	std::vector<int> FindValidatedStrides(const Process& process, uint64_t firstBlock, const NamePoolLayout& layout);

	int CountEntryNames(const Process& process, uint64_t firstBlock, const NamePoolLayout& layout, int stride);

	bool DetectNamePool(const Process& process, uint64_t gNames, NamePoolLayout& layout, std::vector<int>& validatedStrides);

	bool DetectLegacyNames(const Process& process, uint64_t gNames, NamePoolLayout& layout);

	void RefineNamePool(const Process& process, uint64_t gNames, NamePoolLayout& layout, const std::vector<int>& validatedStrides, const std::vector<uint32_t>& comparisonIndices);

	std::vector<uint32_t> ReadComparisonIndices(const Process& process, const std::vector<uint64_t>& objects, int nameOffset);
}
