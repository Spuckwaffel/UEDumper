#pragma once

#include "Core/Objects/UObject.hpp"
#include "Core/Properties/BoolProperty.hpp"
#include "Core/Properties/Property.hpp"
#include "Core/Reflection/FieldType.hpp"
#include "Core/Reflection/Member.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace TypeResolver
{
	[[nodiscard]] Reflection::FieldType ResolveType(const Property& property);

	[[nodiscard]] Reflection::FieldType ResolveBaseType(const Property& property);

	[[nodiscard]] std::vector<Reflection::FieldType> SubTypes(const Property& property);

	[[nodiscard]] std::string TypeName(const Property& property);

	[[nodiscard]] int Alignment(PropertyKind kind, int elementSize);

	[[nodiscard]] std::string CppName(const UObject& object);

	[[nodiscard]] std::string PackageName(const UObject& object);

	[[nodiscard]] std::string FunctionFlagsString(uint32_t functionFlags);

	[[nodiscard]] bool IsBitField(const BoolProperty& property);

	[[nodiscard]] int BitPosition(uint8_t byteMask);

	bool WriteWidePointerAsBytes(Reflection::Member& member);
}
