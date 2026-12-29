#include "Core/Properties/Property.hpp"

#include "Core/Objects/UClass.hpp"
#include "Core/Properties/FField.hpp"

std::string Property::Name() const
{
	if (!*this)
		return "None";

	if (family == PropertyFamily::FFieldBased)
		return FField(engine, address).NameString();

	return UObject(engine, address).NameString();
}

std::string Property::ClassName() const
{
	if (!*this)
		return "None";

	if (family == PropertyFamily::FFieldBased)
		return FField(engine, address).Class().NameString();

	return UObject(engine, address).Class().NameString();
}

PropertyKind Property::Kind() const
{
	return PropertyKindFromClassName(ClassName());
}
