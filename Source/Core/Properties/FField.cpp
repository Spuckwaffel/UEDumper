#include "Core/Properties/FField.hpp"

FFieldClass FField::Class() const
{
	if (!*this)
		return {};

	return FFieldClass(engine, engine->ReadMember<uint64_t>(address, engine->Offsets().ffield.classPrivate));
}

FField FField::Next() const
{
	if (!*this)
		return {};

	return FField(engine, engine->ReadMember<uint64_t>(address, engine->Offsets().ffield.next));
}

FName FField::Name() const
{
	if (!*this)
		return {};

	return engine->ReadName(address, engine->Offsets().ffield.namePrivate);
}

std::string FField::NameString() const
{
	if (!*this)
		return "None";

	return engine->Names().ToString(Name());
}
