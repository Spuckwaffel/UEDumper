#pragma once

#include "Core/Properties/PropertyKind.hpp"
#include "Core/Reflection/TypeInfo.hpp"

#include <string>
#include <vector>

namespace Reflection
{
	struct FieldType
	{
		const TypeInfo* info = nullptr;
		bool clickable = false;
		PropertyKind kind = PropertyKind::Unknown;
		std::string name;
		std::vector<FieldType> subTypes;
		int size = 0;
		int alignment = 0;
		bool isReference = false;

		FieldType() = default;

		FieldType(bool clickable, PropertyKind kind, std::string name, std::vector<FieldType> subTypes = {});

		[[nodiscard]] char TypeShort() const;

		[[nodiscard]] bool IsPointer() const;

		[[nodiscard]] bool IsDelegate() const;

		[[nodiscard]] std::string ToCpp(bool addTypePrefix = true) const;

		explicit operator bool() const { return kind != PropertyKind::Unknown; }
	};

	[[nodiscard]] std::string MakeValidIdentifier(const std::string& name);
}
