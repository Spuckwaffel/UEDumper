#pragma once

#include "Core/Reflection/Database.hpp"

#include <string>
#include <vector>

namespace Live
{
	enum class AlignmentRule
	{
		Unknown,
		Four,
		Eight,
		ElementSize
	};

	enum class StructLayoutMode
	{
		ReflectedFields,
		IncludePadding
	};

	[[nodiscard]] int ResolveAlignment(AlignmentRule rule, int elementSize);

	[[nodiscard]] AlignmentRule AlignmentRuleOf(PropertyKind kind);

	class Layout
	{
	public:
		Layout(const Reflection::Database& database, int nameSize);

		[[nodiscard]] int NameSize() const { return nameSize; }

		[[nodiscard]] Reflection::Struct* FindStruct(const std::string& cppName) const;

		[[nodiscard]] Reflection::Enum* FindEnum(const std::string& cppName) const;

		[[nodiscard]] int TypeSize(const Reflection::FieldType& type) const;

		[[nodiscard]] int TypeAlignment(const Reflection::FieldType& type) const;

		[[nodiscard]] int MemberElementSize(const Reflection::Member& member) const;

		[[nodiscard]] int MemberStorageSize(const Reflection::Member& member) const;

		[[nodiscard]] static const Reflection::Member* FindMember(const Reflection::Struct* structure, const std::string& memberName);

		[[nodiscard]] std::vector<Reflection::Member> BuildStructLayout(const Reflection::Struct* structure, StructLayoutMode layoutMode) const;

	private:
		const Reflection::Database& database;
		int nameSize = 0;
	};
}
