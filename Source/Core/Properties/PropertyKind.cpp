#include "Core/Properties/PropertyKind.hpp"

#include "Core/Base/EngineName.hpp"

#include <array>
#include <utility>

namespace
{
	constexpr std::array<std::pair<std::string_view, PropertyKind>, 35> classNameKinds{ {
		{ "StructProperty", PropertyKind::StructProperty },
		{ "ObjectProperty", PropertyKind::ObjectProperty },
		{ "ObjectPtrProperty", PropertyKind::ObjectProperty },
		{ "SoftObjectProperty", PropertyKind::SoftObjectProperty },
		{ "LazyObjectProperty", PropertyKind::LazyObjectProperty },
		{ "FloatProperty", PropertyKind::FloatProperty },
		{ "ByteProperty", PropertyKind::ByteProperty },
		{ "BoolProperty", PropertyKind::BoolProperty },
		{ "IntProperty", PropertyKind::IntProperty },
		{ "Int8Property", PropertyKind::Int8Property },
		{ "Int16Property", PropertyKind::Int16Property },
		{ "Int64Property", PropertyKind::Int64Property },
		{ "UInt16Property", PropertyKind::UInt16Property },
		{ "UInt32Property", PropertyKind::UInt32Property },
		{ "UInt64Property", PropertyKind::UInt64Property },
		{ "NameProperty", PropertyKind::NameProperty },
		{ "DelegateProperty", PropertyKind::DelegateProperty },
		{ "SetProperty", PropertyKind::SetProperty },
		{ "ArrayProperty", PropertyKind::ArrayProperty },
		{ "WeakObjectProperty", PropertyKind::WeakObjectProperty },
		{ "StrProperty", PropertyKind::StrProperty },
		{ "TextProperty", PropertyKind::TextProperty },
		{ "MulticastSparseDelegateProperty", PropertyKind::MulticastSparseDelegateProperty },
		{ "EnumProperty", PropertyKind::EnumProperty },
		{ "DoubleProperty", PropertyKind::DoubleProperty },
		{ "MulticastDelegateProperty", PropertyKind::MulticastDelegateProperty },
		{ "ClassProperty", PropertyKind::ClassProperty },
		{ "ClassPtrProperty", PropertyKind::ClassProperty },
		{ "MulticastInlineDelegateProperty", PropertyKind::MulticastInlineDelegateProperty },
		{ "MapProperty", PropertyKind::MapProperty },
		{ "InterfaceProperty", PropertyKind::InterfaceProperty },
		{ "FieldPathProperty", PropertyKind::FieldPathProperty },
		{ "SoftClassProperty", PropertyKind::SoftClassProperty },
		{ "AssetObjectProperty", PropertyKind::SoftObjectProperty },
		{ "AssetClassProperty", PropertyKind::SoftClassProperty },
	} };
}

PropertyKind PropertyKindFromClassName(const std::string_view className)
{
	for (const auto& [name, kind] : classNameKinds)
	{
		if (EngineName::Equals(name, className))
			return kind;
	}

	return PropertyKind::Unknown;
}

std::string_view PropertyKindName(const PropertyKind kind)
{
	for (const auto& [name, candidateKind] : classNameKinds)
	{
		if (candidateKind == kind)
			return name;
	}

	return "Unknown";
}
