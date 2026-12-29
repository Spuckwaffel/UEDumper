#pragma once

#include "Core/Objects/UField.hpp"

#include <string>
#include <utility>
#include <vector>

class UEnum : public UField
{
public:
	using UField::UField;

	[[nodiscard]] std::vector<std::pair<std::string, int64_t>> Entries() const;
};
