#pragma once

#include <cstdint>

namespace PointerValidation
{
	constexpr bool IsPlausiblePointer(const uint64_t address)
	{
		return address >= 0x10000 && address < 0x800000000000 && (address & 0x7) == 0;
	}
}
