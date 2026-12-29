#include "Core/Objects/UClass.hpp"

UObject UClass::DefaultObject() const
{
	return UObject(engine, ReadPointer(engine->Offsets().classOffsets.classDefaultObject));
}
