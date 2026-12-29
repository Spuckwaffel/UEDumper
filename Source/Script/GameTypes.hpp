#pragma once

#include "Core/Reflection/Database.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace GameTypes
{
	enum class ValueKind
	{
		Nil,
		Boolean,
		Integer,
		Float,
		String,
		Object,
		Struct,
		Array,
	};

	enum class Encoding
	{
		Boolean,
		Bit,
		Signed,
		Unsigned,
		Float,
		Double,
		Enum,
		Object,
		String,
		Name,
		Struct,
		Array,
	};

	struct Field
	{
		ValueKind kind = ValueKind::Nil;
		Encoding encoding = Encoding::Signed;
		int size = 0;
		int bitOffset = 0;
		const Reflection::Struct* structure = nullptr;
		const Reflection::FieldType* type = nullptr;
	};

	struct ResolvedMember
	{
		const Reflection::Member* member = nullptr;
		const Reflection::Struct* owner = nullptr;
		std::string name;
		Field field;
	};

	[[nodiscard]] const Reflection::Struct* FindStruct(const Reflection::Database& database, std::string_view cppName);

	[[nodiscard]] const Reflection::Enum* FindEnum(const Reflection::Database& database, std::string_view cppName);

	[[nodiscard]] std::optional<int64_t> EnumValue(const Reflection::Enum& enumeration, std::string_view key);

	[[nodiscard]] std::expected<Field, std::string> Classify(const Reflection::Database& database, const Reflection::FieldType& type, int size, bool isBit, int bitOffset);

	[[nodiscard]] std::expected<ResolvedMember, std::string> FindMember(const Reflection::Database& database, const Reflection::Struct& structure, std::string_view name);

	[[nodiscard]] std::expected<Field, std::string> ArrayElement(const Reflection::Database& database, const Field& array);

	[[nodiscard]] bool Inherits(const Reflection::Struct& derived, const Reflection::Struct& base);

	[[nodiscard]] std::string ClassName(const Reflection::Struct& structure);

	[[nodiscard]] std::string CppName(const Reflection::Struct& structure);
}
