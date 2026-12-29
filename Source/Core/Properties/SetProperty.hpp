#pragma once

#include "Core/Properties/Property.hpp"

class SetProperty : public Property
{
public:
	using Property::Property;

	[[nodiscard]] Property ElementProperty() const { return Property(engine, ReadPointer(Offsets().setProperty.elementProperty), family); }
};
