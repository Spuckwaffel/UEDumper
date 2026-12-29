#pragma once

#include "Core/Properties/Property.hpp"

class MapProperty : public Property
{
public:
	using Property::Property;

	[[nodiscard]] Property KeyProperty() const { return Property(engine, ReadPointer(Offsets().mapProperty.keyProperty), family); }

	[[nodiscard]] Property ValueProperty() const { return Property(engine, ReadPointer(Offsets().mapProperty.valueProperty), family); }
};
