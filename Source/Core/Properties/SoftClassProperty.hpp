#pragma once

#include "Core/Properties/Property.hpp"
#include "Core/Objects/UClass.hpp"

class SoftClassProperty : public Property
{
public:
	using Property::Property;

	[[nodiscard]] UClass MetaClass() const { return UClass(engine, ReadPointer(Offsets().softClassProperty.metaClass)); }
};
