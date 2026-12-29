#include "Core/Live/Layout.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Live/Containers.hpp"
#include "Core/Reflection/BasicTypes.hpp"

#include <algorithm>
#include <format>
#include <limits>

namespace
{
	constexpr int textSize = 0x18;
	constexpr int weakObjectSize = 8;
}

int Live::ResolveAlignment(const AlignmentRule rule, const int elementSize)
{
	switch (rule)
	{
	case AlignmentRule::Four: return 4;
	case AlignmentRule::Eight: return 8;
	case AlignmentRule::ElementSize: return elementSize == 1 || elementSize == 2 || elementSize == 4 || elementSize == 8 ? elementSize : 0;
	default: return 0;
	}
}

Live::AlignmentRule Live::AlignmentRuleOf(const PropertyKind kind)
{
	switch (kind)
	{
	case PropertyKind::BoolProperty:
	case PropertyKind::ByteProperty:
	case PropertyKind::EnumProperty:
	case PropertyKind::Int8Property:
	case PropertyKind::Int16Property:
	case PropertyKind::IntProperty:
	case PropertyKind::Int64Property:
	case PropertyKind::UInt16Property:
	case PropertyKind::UInt32Property:
	case PropertyKind::UInt64Property:
	case PropertyKind::FloatProperty:
	case PropertyKind::DoubleProperty: return AlignmentRule::ElementSize;

	case PropertyKind::NameProperty:
	case PropertyKind::WeakObjectProperty: return AlignmentRule::Four;

	case PropertyKind::StrProperty:
	case PropertyKind::TextProperty:
	case PropertyKind::ArrayProperty:
	case PropertyKind::SetProperty:
	case PropertyKind::MapProperty:
	case PropertyKind::ObjectProperty:
	case PropertyKind::ClassProperty:
	case PropertyKind::InterfaceProperty: return AlignmentRule::Eight;

	default: return AlignmentRule::Unknown;
	}
}

Live::Layout::Layout(const Reflection::Database& database, const int nameSize) : database(database), nameSize(nameSize) {}

Reflection::Struct* Live::Layout::FindStruct(const std::string& cppName) const
{
	return database.FindStructByCppName(cppName);
}

Reflection::Enum* Live::Layout::FindEnum(const std::string& cppName) const
{
	return database.FindEnumByCppName(cppName);
}

int Live::Layout::TypeSize(const Reflection::FieldType& type) const
{
	if (type.size > 0)
		return type.size;

	if (type.kind == PropertyKind::ObjectProperty || type.kind == PropertyKind::ClassProperty)
		return sizeof(uint64_t);

	if (const auto basicSize = Reflection::BasicTypes::Size(type.name); basicSize > 0)
		return basicSize;

	switch (type.kind)
	{
	case PropertyKind::ArrayProperty:
	case PropertyKind::StrProperty: return arrayHeaderSize;

	case PropertyKind::TextProperty: return type.name == "FString" ? arrayHeaderSize : textSize;

	case PropertyKind::MapProperty:
	case PropertyKind::SetProperty: return database.ContainerSize();

	case PropertyKind::WeakObjectProperty: return weakObjectSize;

	case PropertyKind::NameProperty: return nameSize;

	case PropertyKind::ByteProperty: return sizeof(uint8_t);

	case PropertyKind::EnumProperty:
	{
		const auto enumInfo = FindEnum(type.name);
		return enumInfo ? enumInfo->size : 0;
	}

	default: break;
	}

	if (const auto structInfo = FindStruct(type.name))
		return structInfo->maxSize > 0 ? structInfo->maxSize : structInfo->size;

	return 0;
}

int Live::Layout::TypeAlignment(const Reflection::FieldType& type) const
{
	if (type.alignment > 0)
		return type.alignment;

	if (type.kind == PropertyKind::StructProperty)
	{
		const auto structInfo = FindStruct(type.name);
		return structInfo ? structInfo->minAlignment : 0;
	}

	return ResolveAlignment(AlignmentRuleOf(type.kind), TypeSize(type));
}

int Live::Layout::MemberElementSize(const Reflection::Member& member) const
{
	if (member.arrayDim > 1 && member.size > 0)
		return member.size / member.arrayDim;

	return member.size > 0 ? member.size : TypeSize(member.type);
}

int Live::Layout::MemberStorageSize(const Reflection::Member& member) const
{
	return MemberElementSize(member) * std::max(member.arrayDim, 1);
}

const Reflection::Member* Live::Layout::FindMember(const Reflection::Struct* structure, const std::string& memberName)
{
	if (!structure)
		return nullptr;

	const auto findIn = [&memberName](const Reflection::Struct* owner) -> const Reflection::Member*
	{
		const auto member = std::ranges::find_if(owner->definedMembers, [&memberName](const Reflection::Member& candidate) { return EngineName::Equals(candidate.name, memberName); });
		return member != owner->definedMembers.end() ? &*member : nullptr;
	};

	if (const auto member = findIn(structure))
		return member;

	for (const auto super : structure->supers)
	{
		if (const auto member = super ? findIn(super) : nullptr)
			return member;
	}

	return nullptr;
}

std::vector<Reflection::Member> Live::Layout::BuildStructLayout(const Reflection::Struct* structure, const StructLayoutMode layoutMode) const
{
	if (!structure)
		return {};

	std::vector<Reflection::Member> reflected;

	const auto collect = [&reflected](const Reflection::Struct* owner)
	{
		for (const auto& member : owner->definedMembers)
		{
			if (!member.missed)
				reflected.push_back(member);
		}
	};

	for (const auto super : structure->supers)
	{
		if (super)
			collect(super);
	}

	collect(structure);

	std::ranges::stable_sort(reflected, {}, &Reflection::Member::offset);

	const auto duplicates = std::ranges::unique(reflected, [](const Reflection::Member& first, const Reflection::Member& second)
	{ return first.name == second.name && first.type.name == second.type.name && first.offset == second.offset && first.size == second.size && first.bitOffset == second.bitOffset; });

	reflected.erase(duplicates.begin(), duplicates.end());

	if (layoutMode == StructLayoutMode::ReflectedFields)
		return reflected;

	std::vector<Reflection::Member> layout;
	layout.reserve(reflected.size() * 2 + 1);

	int cursor = 0;

	const auto padTo = [&](const int offset)
	{
		if (offset <= cursor)
			return;

		Reflection::Member padding;
		padding.missed = true;
		padding.type = Reflection::FieldType(false, PropertyKind::BoolProperty, std::string(Reflection::BasicTypes::UnsignedChar));
		padding.offset = cursor;
		padding.size = offset - cursor;
		padding.name = std::format("UnknownData_0x{:X}[0x{:X}]", padding.offset, padding.size);

		layout.push_back(std::move(padding));
	};

	for (const auto& member : reflected)
	{
		padTo(member.offset);

		layout.push_back(member);

		const auto storageSize = MemberStorageSize(member);
		if (member.offset <= std::numeric_limits<int>::max() - storageSize)
			cursor = std::max(cursor, member.offset + storageSize);
	}

	padTo(structure->maxSize > 0 ? structure->maxSize : structure->size);

	return layout;
}
