#pragma once

#include "Core/Properties/Property.hpp"
#include "Core/Objects/UClass.hpp"

class ObjectPropertyBase : public Property
{
public:
	using Property::Property;

	[[nodiscard]] UClass PropertyClass() const { return UClass(engine, ReadPointer(Offsets().objectProperty.propertyClass)); }
};
