#include "Core/Properties/FFieldClass.hpp"

FName FFieldClass::Name() const
{
	if (!*this)
		return {};

	return engine->ReadName(address, engine->Offsets().fieldClass.name);
}

std::string FFieldClass::NameString() const
{
	if (!*this)
		return "None";

	return engine->Names().ToString(Name());
}
