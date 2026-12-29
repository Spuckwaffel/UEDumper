#pragma once

#include "Core/Properties/Property.hpp"
#include "Core/Objects/UFunction.hpp"

class MulticastDelegateProperty : public Property
{
public:
	using Property::Property;

	[[nodiscard]] UFunction SignatureFunction() const { return UFunction(engine, ReadPointer(Offsets().multicastDelegateProperty.signatureFunction)); }
};
