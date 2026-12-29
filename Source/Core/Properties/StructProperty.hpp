#pragma once

#include "Core/Properties/Property.hpp"
#include "Core/Objects/UScriptStruct.hpp"

class StructProperty : public Property
{
public:
	using Property::Property;

	[[nodiscard]] UScriptStruct Struct() const { return UScriptStruct(engine, ReadPointer(Offsets().structProperty.structObject)); }
};
