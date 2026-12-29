#pragma once

#include "Core/Properties/Property.hpp"
#include "Core/Objects/UClass.hpp"

class InterfaceProperty : public Property
{
public:
	using Property::Property;

	[[nodiscard]] UClass InterfaceClass() const { return UClass(engine, ReadPointer(Offsets().interfaceProperty.interfaceClass)); }
};
