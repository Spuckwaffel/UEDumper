#pragma once

namespace Reflection
{
	struct Struct;
	struct Enum;

	enum class TypeKind
	{
		Struct,
		Class,
		Enum,
	};

	struct TypeInfo
	{
		TypeKind kind = TypeKind::Struct;
		Struct* structure = nullptr;
		Enum* enumeration = nullptr;
	};
}
