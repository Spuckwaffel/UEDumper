#pragma once

#include "Core/Objects/UField.hpp"

#include <vector>

class FField;
class Property;

class UStruct : public UField
{
public:
	using UField::UField;

	[[nodiscard]] UStruct Super() const;

	[[nodiscard]] UField Children() const;

	[[nodiscard]] FField ChildProperties() const;

	[[nodiscard]] int32_t PropertiesSize() const;

	[[nodiscard]] int32_t MinAlignment() const;

	[[nodiscard]] std::vector<Property> Properties() const;

	[[nodiscard]] std::vector<UField> ChildFields() const;
};
