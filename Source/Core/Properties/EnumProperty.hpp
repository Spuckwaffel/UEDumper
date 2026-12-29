#pragma once

#include "Core/Properties/Property.hpp"
#include "Core/Objects/UEnum.hpp"

class EnumProperty : public Property
{
public:
	using Property::Property;

	[[nodiscard]] UEnum Enum() const { return UEnum(engine, ReadPointer(Offsets().enumProperty.enumObject)); }
};
