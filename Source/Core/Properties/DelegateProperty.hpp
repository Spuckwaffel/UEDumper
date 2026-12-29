#pragma once

#include "Core/Properties/Property.hpp"
#include "Core/Objects/UFunction.hpp"

class DelegateProperty : public Property
{
public:
	using Property::Property;

	[[nodiscard]] UFunction SignatureFunction() const { return UFunction(engine, ReadPointer(Offsets().delegateProperty.signatureFunction)); }
};
