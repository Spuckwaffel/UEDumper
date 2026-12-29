#include "Script/GameTypes.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Export/Identifier.hpp"
#include "Core/Reflection/BasicTypes.hpp"

#include <format>

namespace GameTypes
{
	namespace
	{
		constexpr int pointerSize = 8;
		constexpr int stringSize = 16;
		constexpr int nameSize = 8;

		std::expected<Field, std::string> ObjectField(const Reflection::Database& database, const Reflection::FieldType& type)
		{
			const auto* structure = FindStruct(database, type.name);
			if (!structure)
				return std::unexpected(std::format("the class {} isn't in the dump", type.name));

			return Field{ .kind = ValueKind::Object, .encoding = Encoding::Object, .size = pointerSize, .structure = structure, .type = &type };
		}

		int DefaultSize(const Field& field)
		{
			switch (field.encoding)
			{
			case Encoding::Boolean:
			case Encoding::Bit: return 1;
			case Encoding::Float: return 4;
			case Encoding::Double: return 8;
			case Encoding::Object: return pointerSize;
			case Encoding::String: return stringSize;
			case Encoding::Name: return nameSize;
			case Encoding::Struct: return field.structure ? field.structure->size : 0;
			case Encoding::Array: return stringSize;
			default: return field.type ? Reflection::BasicTypes::Size(field.type->name) : 0;
			}
		}
	}

	const Reflection::Struct* FindStruct(const Reflection::Database& database, const std::string_view cppName)
	{
		return database.FindStructByCppName(std::string(cppName));
	}

	const Reflection::Enum* FindEnum(const Reflection::Database& database, const std::string_view cppName)
	{
		return database.FindEnumByCppName(std::string(cppName));
	}

	std::optional<int64_t> EnumValue(const Reflection::Enum& enumeration, const std::string_view key)
	{
		const auto prefix = Identifier::Sanitize(enumeration.cppName) + "__";

		for (const auto& [memberName, value] : enumeration.members)
		{
			const auto name = Identifier::Sanitize(memberName);

			if (EngineName::Equals(name, key) || (EngineName::StartsWith(name, prefix) && EngineName::Equals(std::string_view(name).substr(prefix.size()), key)))
				return value;
		}

		return std::nullopt;
	}

	std::expected<Field, std::string> Classify(const Reflection::Database& database, const Reflection::FieldType& type, const int size, const bool isBit, const int bitOffset)
	{
		Field field{ .size = size, .bitOffset = bitOffset, .type = &type };

		switch (type.kind)
		{
		case PropertyKind::BoolProperty:
			field.kind = ValueKind::Boolean;
			field.encoding = isBit ? Encoding::Bit : Encoding::Boolean;
			break;

		case PropertyKind::FloatProperty:
			field.kind = ValueKind::Float;
			field.encoding = Encoding::Float;
			break;

		case PropertyKind::DoubleProperty:
			field.kind = ValueKind::Float;
			field.encoding = Encoding::Double;
			break;

		case PropertyKind::Int8Property:
		case PropertyKind::Int16Property:
		case PropertyKind::IntProperty:
		case PropertyKind::Int64Property:
			field.kind = ValueKind::Integer;
			field.encoding = Encoding::Signed;
			break;

		case PropertyKind::UInt16Property:
		case PropertyKind::UInt32Property:
		case PropertyKind::UInt64Property:
			field.kind = ValueKind::Integer;
			field.encoding = Encoding::Unsigned;
			break;

		case PropertyKind::ByteProperty:
		{
			const bool isEnumByte = FindEnum(database, type.name) || (type.subTypes.size() == 1 && FindEnum(database, type.subTypes.front().name));

			field.kind = ValueKind::Integer;
			field.encoding = isEnumByte ? Encoding::Enum : Encoding::Unsigned;
			break;
		}

		case PropertyKind::EnumProperty:
			field.kind = ValueKind::Integer;
			field.encoding = Encoding::Enum;
			break;

		case PropertyKind::ObjectProperty:
		case PropertyKind::ClassProperty:
		{
			auto objectField = ObjectField(database, type);
			if (!objectField)
				return objectField;

			field = *objectField;
			break;
		}

		case PropertyKind::StrProperty:
			field.kind = ValueKind::String;
			field.encoding = Encoding::String;
			break;

		case PropertyKind::NameProperty:
			field.kind = ValueKind::String;
			field.encoding = Encoding::Name;
			break;

		case PropertyKind::StructProperty:
			field.structure = FindStruct(database, type.name);

			if (!field.structure)
				return std::unexpected(std::format("the struct {} isn't in the dump", type.name));

			field.kind = ValueKind::Struct;
			field.encoding = Encoding::Struct;
			break;

		case PropertyKind::ArrayProperty:
			if (type.subTypes.size() != 1)
				return std::unexpected(std::string("the array has no element type"));

			field.kind = ValueKind::Array;
			field.encoding = Encoding::Array;
			break;

		default: return std::unexpected(std::format("{} values aren't supported in scripts", PropertyKindName(type.kind)));
		}

		if (field.size <= 0)
			field.size = DefaultSize(field);

		if (field.size <= 0)
			return std::unexpected(std::format("the size of {} is unknown", type.name));

		return field;
	}

	std::expected<ResolvedMember, std::string> FindMember(const Reflection::Database& database, const Reflection::Struct& structure, const std::string_view name)
	{
		const Reflection::Struct* current = &structure;
		size_t superIndex = 0;

		while (current)
		{
			const Reflection::Member* found = nullptr;
			int matches = 0;

			for (const auto& member : current->definedMembers)
			{
				if (member.missed || !EngineName::Equals(Identifier::Sanitize(member.name), name))
					continue;

				found = &member;
				matches++;
			}

			if (matches > 1)
				return std::unexpected(std::format("{} has {} members named {}", CppName(*current), matches, name));

			if (found)
			{
				if (!EngineName::Equals(Identifier::Sanitize(found->name, true), name))
					return std::unexpected(std::format("{}.{} has no valid C++ name", CppName(*current), found->name));

				if (found->arrayDim > 1)
					return std::unexpected(std::format("{}.{} is a fixed size array, which scripts can't use", CppName(*current), name));

				auto field = Classify(database, found->type, found->size, found->isBit, found->bitOffset);
				if (!field)
					return std::unexpected(std::format("{}.{}: {}", CppName(*current), name, field.error()));

				return ResolvedMember{ .member = found, .owner = current, .name = Identifier::Sanitize(found->name), .field = *field };
			}

			current = superIndex < structure.supers.size() ? structure.supers[superIndex++] : nullptr;
		}

		return std::unexpected(std::format("{} has no member {}", CppName(structure), name));
	}

	std::expected<Field, std::string> ArrayElement(const Reflection::Database& database, const Field& array)
	{
		const auto& elementType = array.type->subTypes.front();

		auto element = Classify(database, elementType, elementType.size, false, 0);
		if (!element)
			return std::unexpected("array element: " + element.error());

		if (element->kind == ValueKind::Array)
			return std::unexpected(std::string("arrays of arrays aren't supported"));

		return element;
	}

	bool Inherits(const Reflection::Struct& derived, const Reflection::Struct& base)
	{
		if (&derived == &base)
			return true;

		for (const auto* super : derived.supers)
		{
			if (super == &base)
				return true;
		}

		return false;
	}

	std::string ClassName(const Reflection::Struct& structure)
	{
		const auto nameStart = structure.fullName.find_last_of('.');

		return nameStart == std::string::npos ? structure.fullName : structure.fullName.substr(nameStart + 1);
	}

	std::string CppName(const Reflection::Struct& structure)
	{
		return Identifier::Sanitize(structure.cppName);
	}
}
