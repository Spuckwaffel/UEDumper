#pragma once

#include <string_view>

enum class PropertyKind
{
	Unknown,
	StructProperty,
	ObjectProperty,
	SoftObjectProperty,
	LazyObjectProperty,
	FloatProperty,
	ByteProperty,
	BoolProperty,
	IntProperty,
	Int8Property,
	Int16Property,
	Int64Property,
	UInt16Property,
	UInt32Property,
	UInt64Property,
	NameProperty,
	DelegateProperty,
	SetProperty,
	ArrayProperty,
	WeakObjectProperty,
	StrProperty,
	TextProperty,
	MulticastSparseDelegateProperty,
	EnumProperty,
	DoubleProperty,
	MulticastDelegateProperty,
	ClassProperty,
	MulticastInlineDelegateProperty,
	MapProperty,
	InterfaceProperty,
	FieldPathProperty,
	SoftClassProperty,
};

PropertyKind PropertyKindFromClassName(std::string_view className);

std::string_view PropertyKindName(PropertyKind kind);
