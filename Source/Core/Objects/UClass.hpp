#pragma once

#include "Core/Objects/UStruct.hpp"

#include <cstdint>

class UClass : public UStruct
{
public:
	using UStruct::UStruct;

	[[nodiscard]] UObject DefaultObject() const;
};
