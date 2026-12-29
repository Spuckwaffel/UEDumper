#pragma once

#include "Core/Objects/UObject.hpp"

class UField : public UObject
{
public:
	using UObject::UObject;

	[[nodiscard]] UField Next() const { return UField(engine, ReadPointer(engine->Offsets().field.next)); }
};
