#pragma once

#include "Core/Layout/NameOffsets.hpp"

#include <cstdint>
#include <cstring>

struct FName
{
	uint32_t comparisonIndex = 0;
	int32_t number = 0;
	uint32_t displayIndex = 0;

	static FName Decode(const uint8_t* bytes, const NameOffsets& offsets)
	{
		FName name;

		if (offsets.comparisonIndex >= 0)
			std::memcpy(&name.comparisonIndex, bytes + offsets.comparisonIndex, sizeof(name.comparisonIndex));

		if (offsets.number >= 0)
			std::memcpy(&name.number, bytes + offsets.number, sizeof(name.number));

		if (offsets.displayIndex >= 0)
			std::memcpy(&name.displayIndex, bytes + offsets.displayIndex, sizeof(name.displayIndex));
		else
			name.displayIndex = name.comparisonIndex;

		return name;
	}
};
