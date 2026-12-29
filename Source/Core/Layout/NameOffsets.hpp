#pragma once

#include "Core/Layout/RecordBuilder.hpp"

struct NameOffsets
{
	int comparisonIndex = -1;
	int number = -1;
	int displayIndex = -1;
	RecordSize record;

	[[nodiscard]] bool HasSeparateNumber() const { return number >= 0 && number != comparisonIndex; }

	[[nodiscard]] int DecodedNumberOffset() const
	{
		if (number < 0 || HasSeparateNumber())
			return number;

		return comparisonIndex >= 4 ? comparisonIndex - 4 : comparisonIndex + 4;
	}
};
