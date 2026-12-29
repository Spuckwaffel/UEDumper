#pragma once

#include "Core/Properties/Property.hpp"

class ArrayProperty : public Property
{
public:
	using Property::Property;

	[[nodiscard]] Property Inner() const { return Property(engine, ReadPointer(Offsets().arrayProperty.inner), family); }
};
