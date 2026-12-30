#include "Core/Dump/TypeResolver.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Properties/ArrayProperty.hpp"
#include "Core/Properties/ByteProperty.hpp"
#include "Core/Properties/DelegateProperty.hpp"
#include "Core/Properties/EnumProperty.hpp"
#include "Core/Properties/InterfaceProperty.hpp"
#include "Core/Properties/MapProperty.hpp"
#include "Core/Properties/MulticastDelegateProperty.hpp"
#include "Core/Properties/ObjectPropertyBase.hpp"
#include "Core/Properties/SetProperty.hpp"
#include "Core/Properties/SoftClassProperty.hpp"
#include "Core/Properties/StructProperty.hpp"
#include "Core/Reflection/BasicTypes.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <sstream>
#include <utility>

using Reflection::FieldType;

namespace
{
	constexpr int maximumSuperDepth = 256;
	constexpr uint8_t fullFieldMask = 0xFF;

	constexpr std::string_view objectPathName = "/Script/CoreUObject.Object";
	constexpr std::string_view actorPathName = "/Script/Engine.Actor";

	constexpr std::array<std::pair<uint32_t, std::string_view>, 29> functionFlagNames{ {
		{ 0x00000001, "Final|" },
		{ 0x00000002, "RequiredAPI|" },
		{ 0x00000004, "BlueprintAuthorityOnly|" },
		{ 0x00000008, "BlueprintCosmetic|" },
		{ 0x00000040, "Net|" },
		{ 0x00000080, "NetReliable|" },
		{ 0x00000100, "NetRequest|" },
		{ 0x00000200, "Exec|" },
		{ 0x00000400, "Native|" },
		{ 0x00000800, "Event|" },
		{ 0x00001000, "NetResponse|" },
		{ 0x00002000, "Static|" },
		{ 0x00004000, "NetMulticast|" },
		{ 0x00010000, "MulticastDelegate|" },
		{ 0x00020000, "Public|" },
		{ 0x00040000, "Private|" },
		{ 0x00080000, "Protected|" },
		{ 0x00100000, "Delegate|" },
		{ 0x00200000, "NetServer|" },
		{ 0x00400000, "HasOutParms|" },
		{ 0x00800000, "HasDefaults|" },
		{ 0x01000000, "NetClient|" },
		{ 0x02000000, "DLLImport|" },
		{ 0x04000000, "BlueprintCallable|" },
		{ 0x08000000, "BlueprintEvent|" },
		{ 0x10000000, "BlueprintPure|" },
		{ 0x20000000, "EditorOnly|" },
		{ 0x40000000, "Const|" },
		{ 0x80000000, "NetValidate|" },
	} };

	bool UsesUObjectProperties(const Property& property)
	{
		return property.Family() == PropertyFamily::UObjectBased;
	}

	PropertyKind EffectiveKind(const Property& property)
	{
		const auto kind = property.Kind();

		if (!UsesUObjectProperties(property) || kind != PropertyKind::Unknown)
			return kind;

		if (UObject(property.GetEngine(), property.Address()).IsA("ObjectPropertyBase"))
			return PropertyKind::ObjectProperty;

		return kind;
	}

	std::string PrefixedName(const std::string_view prefix, std::string name)
	{
		if (!name.empty() && name.front() >= 'a' && name.front() <= 'z')
			name.front() = static_cast<char>(name.front() - 'a' + 'A');

		return std::string(prefix) + name;
	}

	std::string ClassCppName(const UObject& classObject)
	{
		return classObject ? TypeResolver::CppName(classObject) : std::string("UObject");
	}

	FieldType ObjectSubType(const UObject& object)
	{
		return FieldType(true, PropertyKind::ObjectProperty, ClassCppName(object));
	}

	std::string BoolTypeName(const BoolProperty& property)
	{
		const auto fieldMask = property.FieldMask();

		return std::string(fieldMask == fullFieldMask || fieldMask == property.ByteMask() ? Reflection::BasicTypes::Boolean : Reflection::BasicTypes::UnsignedChar);
	}

	FieldType UnknownType(const Property& property)
	{
		return FieldType(false, PropertyKind::Unknown, UsesUObjectProperties(property) ? property.ClassName() : property.Name());
	}

	FieldType UObjectBaseType(const Property& property, const PropertyKind kind)
	{
		using namespace Reflection::BasicTypes;

		switch (kind)
		{
		case PropertyKind::DoubleProperty: return FieldType(false, kind, std::string(Double));
		case PropertyKind::FloatProperty: return FieldType(false, kind, std::string(Float));
		case PropertyKind::IntProperty: return FieldType(false, kind, std::string(Int32));
		case PropertyKind::Int16Property: return FieldType(false, kind, std::string(Int16));
		case PropertyKind::Int64Property: return FieldType(false, kind, std::string(Int64));
		case PropertyKind::Int8Property: return FieldType(false, kind, std::string(Int8));
		case PropertyKind::UInt16Property: return FieldType(false, kind, std::string(UInt16));
		case PropertyKind::UInt32Property: return FieldType(false, kind, std::string(UInt32));
		case PropertyKind::UInt64Property: return FieldType(false, kind, std::string(UInt64));
		case PropertyKind::TextProperty: return FieldType(true, kind, "FText");
		case PropertyKind::StrProperty: return FieldType(true, kind, "FString");
		case PropertyKind::NameProperty: return FieldType(true, kind, "FName");
		case PropertyKind::BoolProperty: return FieldType(false, kind, BoolTypeName(property.As<BoolProperty>()));
		case PropertyKind::MulticastDelegateProperty:
		case PropertyKind::MulticastInlineDelegateProperty:
		case PropertyKind::MulticastSparseDelegateProperty: return FieldType(true, PropertyKind::MulticastDelegateProperty, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));

		case PropertyKind::DelegateProperty: return FieldType(true, kind, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));

		case PropertyKind::ClassProperty:
			if (property.As<ObjectPropertyBase>().PropertyClass())
				return FieldType(true, kind, TypeResolver::TypeName(property));
			break;

		case PropertyKind::StructProperty:
			if (property.As<StructProperty>().Struct())
				return FieldType(true, kind, TypeResolver::TypeName(property));
			break;

		case PropertyKind::ByteProperty:
			if (property.As<ByteProperty>().Enum())
				return FieldType(true, kind, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));
			return FieldType(false, kind, TypeResolver::TypeName(property));

		case PropertyKind::ArrayProperty:
			if (property.As<ArrayProperty>().Inner())
				return FieldType(true, kind, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));
			break;

		case PropertyKind::EnumProperty:
			if (property.As<EnumProperty>().Enum())
				return FieldType(true, kind, TypeResolver::TypeName(property));
			break;

		case PropertyKind::MapProperty:
		{
			const auto mapProperty = property.As<MapProperty>();
			if (mapProperty.KeyProperty() && mapProperty.ValueProperty())
				return FieldType(true, kind, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));
			break;
		}

		case PropertyKind::SetProperty:
			if (property.As<SetProperty>().ElementProperty())
				return FieldType(true, kind, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));
			break;

		case PropertyKind::InterfaceProperty:
			if (property.As<InterfaceProperty>().InterfaceClass())
				return FieldType(true, kind, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));
			break;

		case PropertyKind::WeakObjectProperty:
		case PropertyKind::LazyObjectProperty:
		case PropertyKind::SoftObjectProperty:
		case PropertyKind::SoftClassProperty:
			if (property.As<ObjectPropertyBase>().PropertyClass())
			{
				const auto resolvedKind = kind == PropertyKind::SoftClassProperty ? PropertyKind::SoftObjectProperty : kind;
				return FieldType(true, resolvedKind, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));
			}
			break;

		case PropertyKind::ObjectProperty:
			if (property.As<ObjectPropertyBase>().PropertyClass())
				return FieldType(true, kind, TypeResolver::TypeName(property));
			break;

		default: break;
		}

		return UnknownType(property);
	}

	std::vector<FieldType> SignatureSubTypes(const UFunction& signature)
	{
		if (!signature)
			return {};

		constexpr uint64_t parmFlag = 0x0000000000000080;
		constexpr uint64_t outParmFlag = 0x0000000000000100;
		constexpr uint64_t returnParmFlag = 0x0000000000000400;

		std::vector<FieldType> subTypes{ FieldType(false, PropertyKind::StructProperty, "void") };

		for (const auto& property : signature.Properties())
		{
			const auto propertyFlags = property.PropertyFlags();

			if (propertyFlags & returnParmFlag)
			{
				subTypes.front() = TypeResolver::ResolveType(property);
				continue;
			}

			if (!(propertyFlags & parmFlag))
				continue;

			auto& parameterType = subTypes.emplace_back(TypeResolver::ResolveType(property));
			parameterType.isReference = (propertyFlags & outParmFlag) != 0;
		}

		return subTypes;
	}

	FieldType FFieldBaseType(const Property& property, const PropertyKind kind)
	{
		using namespace Reflection::BasicTypes;

		switch (kind)
		{
		case PropertyKind::ObjectProperty:
		case PropertyKind::ClassProperty: return FieldType(true, PropertyKind::ObjectProperty, TypeResolver::TypeName(property));
		case PropertyKind::StructProperty: return FieldType(true, kind, TypeResolver::TypeName(property));
		case PropertyKind::Int8Property: return FieldType(false, kind, std::string(Int8));
		case PropertyKind::Int16Property: return FieldType(false, kind, std::string(Int16));
		case PropertyKind::IntProperty: return FieldType(false, kind, std::string(Int32));
		case PropertyKind::Int64Property: return FieldType(false, kind, std::string(Int64));
		case PropertyKind::UInt16Property: return FieldType(false, kind, std::string(UInt16));
		case PropertyKind::UInt32Property: return FieldType(false, kind, std::string(UInt32));
		case PropertyKind::UInt64Property: return FieldType(false, kind, std::string(UInt64));
		case PropertyKind::FloatProperty: return FieldType(false, kind, std::string(Float));
		case PropertyKind::DoubleProperty: return FieldType(false, kind, std::string(Double));
		case PropertyKind::BoolProperty: return FieldType(false, kind, BoolTypeName(property.As<BoolProperty>()));
		case PropertyKind::StrProperty: return FieldType(true, kind, "FString");
		case PropertyKind::NameProperty: return FieldType(true, kind, "FName");
		case PropertyKind::TextProperty: return FieldType(true, kind, "FText");
		case PropertyKind::EnumProperty: return FieldType(true, kind, TypeResolver::TypeName(property));
		case PropertyKind::DelegateProperty: return FieldType(true, kind, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));
		case PropertyKind::FieldPathProperty: return FieldType(true, kind, TypeResolver::TypeName(property));

		case PropertyKind::MulticastDelegateProperty:
		case PropertyKind::MulticastInlineDelegateProperty:
		case PropertyKind::MulticastSparseDelegateProperty: return FieldType(true, PropertyKind::MulticastDelegateProperty, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));

		case PropertyKind::ByteProperty:
			if (property.As<ByteProperty>().Enum())
				return FieldType(true, kind, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));
			return FieldType(false, kind, TypeResolver::TypeName(property));

		case PropertyKind::ArrayProperty:
		case PropertyKind::InterfaceProperty:
		case PropertyKind::MapProperty:
		case PropertyKind::SetProperty:
		case PropertyKind::SoftObjectProperty:
		case PropertyKind::WeakObjectProperty:
		case PropertyKind::SoftClassProperty:
		case PropertyKind::LazyObjectProperty: return FieldType(true, kind, TypeResolver::TypeName(property), TypeResolver::SubTypes(property));

		default: return UnknownType(property);
		}
	}
}

namespace TypeResolver
{
	FieldType ResolveType(const Property& property)
	{
		auto type = ResolveBaseType(property);
		type.size = property.ElementSize();

		if (type.kind == PropertyKind::StructProperty)
			type.alignment = property.As<StructProperty>().Struct().MinAlignment();
		else
			type.alignment = Alignment(type.kind, type.size);

		return type;
	}

	FieldType ResolveBaseType(const Property& property)
	{
		if (!property)
			return FieldType(false, PropertyKind::Unknown, property.Name());

		const auto kind = EffectiveKind(property);

		if (UsesUObjectProperties(property))
			return UObjectBaseType(property, kind);

		return FFieldBaseType(property, kind);
	}

	std::vector<FieldType> SubTypes(const Property& property)
	{
		switch (EffectiveKind(property))
		{
		case PropertyKind::ByteProperty:
		{
			const auto enumeration = property.As<ByteProperty>().Enum();
			if (!enumeration)
				return {};

			return { FieldType(true, PropertyKind::EnumProperty, enumeration.NameString()) };
		}

		case PropertyKind::ArrayProperty: return { ResolveType(property.As<ArrayProperty>().Inner()) };

		case PropertyKind::MapProperty:
		{
			const auto mapProperty = property.As<MapProperty>();
			return { ResolveType(mapProperty.KeyProperty()), ResolveType(mapProperty.ValueProperty()) };
		}

		case PropertyKind::SetProperty: return { ResolveType(property.As<SetProperty>().ElementProperty()) };

		case PropertyKind::DelegateProperty: return SignatureSubTypes(property.As<DelegateProperty>().SignatureFunction());

		case PropertyKind::MulticastDelegateProperty:
		case PropertyKind::MulticastInlineDelegateProperty: return SignatureSubTypes(property.As<MulticastDelegateProperty>().SignatureFunction());

		case PropertyKind::InterfaceProperty: return { FieldType(true, PropertyKind::InterfaceProperty, ClassCppName(property.As<InterfaceProperty>().InterfaceClass())) };

		case PropertyKind::WeakObjectProperty:
		case PropertyKind::SoftObjectProperty:
		case PropertyKind::LazyObjectProperty: return { ObjectSubType(property.As<ObjectPropertyBase>().PropertyClass()) };

		case PropertyKind::SoftClassProperty:
			if (UsesUObjectProperties(property))
				return { ObjectSubType(property.As<ObjectPropertyBase>().PropertyClass()) };
			return { ObjectSubType(property.As<SoftClassProperty>().MetaClass()) };

		default: return {};
		}
	}

	std::string TypeName(const Property& property)
	{
		using namespace Reflection::BasicTypes;

		switch (EffectiveKind(property))
		{
		case PropertyKind::ByteProperty:
			if (property.As<ByteProperty>().Enum())
				return "TEnumAsByte";
			return std::string(UnsignedChar);

		case PropertyKind::UInt16Property: return std::string(UInt16);
		case PropertyKind::UInt32Property: return std::string(UInt32);
		case PropertyKind::UInt64Property: return std::string(UInt64);
		case PropertyKind::Int8Property: return std::string(Int8);
		case PropertyKind::Int16Property: return std::string(Int16);
		case PropertyKind::IntProperty: return std::string(Int32);
		case PropertyKind::Int64Property: return std::string(Int64);
		case PropertyKind::FloatProperty: return std::string(Float);
		case PropertyKind::DoubleProperty: return std::string(Double);
		case PropertyKind::BoolProperty: return BoolTypeName(property.As<BoolProperty>());
		case PropertyKind::ObjectProperty:
		case PropertyKind::ClassProperty: return ClassCppName(property.As<ObjectPropertyBase>().PropertyClass());
		case PropertyKind::InterfaceProperty: return "TScriptInterface";
		case PropertyKind::NameProperty: return "FName";
		case PropertyKind::StructProperty: return CppName(property.As<StructProperty>().Struct());
		case PropertyKind::StrProperty: return "FString";
		case PropertyKind::TextProperty: return "FText";
		case PropertyKind::ArrayProperty: return "TArray";
		case PropertyKind::MapProperty: return "TMap";
		case PropertyKind::SetProperty: return "TSet";
		case PropertyKind::DelegateProperty: return "FDelegateProperty";
		case PropertyKind::MulticastDelegateProperty:
		case PropertyKind::MulticastInlineDelegateProperty: return "FMulticastInlineDelegate";
		case PropertyKind::MulticastSparseDelegateProperty: return "FMulticastSparseDelegate";

		case PropertyKind::EnumProperty:
		{
			const auto enumeration = property.As<EnumProperty>().Enum();
			return enumeration ? enumeration.NameString() : std::string();
		}

		case PropertyKind::WeakObjectProperty: return "TWeakObjectPtr";
		case PropertyKind::SoftObjectProperty:
		case PropertyKind::SoftClassProperty: return "TSoftObjectPtr";
		case PropertyKind::LazyObjectProperty: return "TLazyObjectPtr";
		case PropertyKind::FieldPathProperty: return "FFieldPath";
		default: return property.Name();
		}
	}

	int Alignment(const PropertyKind kind, const int elementSize)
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
		case PropertyKind::DoubleProperty: return elementSize == 1 || elementSize == 2 || elementSize == 4 || elementSize == 8 ? elementSize : 0;

		case PropertyKind::NameProperty:
		case PropertyKind::WeakObjectProperty: return 4;

		case PropertyKind::StrProperty:
		case PropertyKind::TextProperty:
		case PropertyKind::ArrayProperty:
		case PropertyKind::SetProperty:
		case PropertyKind::MapProperty:
		case PropertyKind::ObjectProperty:
		case PropertyKind::ClassProperty:
		case PropertyKind::InterfaceProperty: return 8;

		default: return 0;
		}
	}

	std::string CppName(const UObject& object)
	{
		if (!object)
			return "nil";

		if (!object.IsA("Class"))
			return PrefixedName("F", object.NameString());

		std::string prefix;
		const auto pathName = object.PathName();

		if (EngineName::Equals(pathName, objectPathName))
			prefix = "U";
		else if (EngineName::Equals(pathName, actorPathName))
			prefix = "A";
		else
		{
			auto structure = object.As<UStruct>().Super();

			for (int depth = 0; structure && depth < maximumSuperDepth; depth++)
			{
				const auto superName = structure.NameString();
				const auto superPathName = EngineName::Equals(superName, "Actor") || EngineName::Equals(superName, "Object") ? structure.PathName() : std::string();

				if (EngineName::Equals(superPathName, actorPathName))
				{
					prefix = "A";
					break;
				}

				if (EngineName::Equals(superPathName, objectPathName))
				{
					prefix = "U";
					break;
				}

				structure = structure.Super();
			}
		}

		if (prefix.empty())
		{
			Logger::Log(LogLevel::Warning, "CORE", "Super struct chain of %s doesn't reach UObject, using the U prefix", pathName.c_str());
			prefix = "U";
		}

		return PrefixedName(prefix, object.NameString());
	}

	std::string PackageName(const UObject& object)
	{
		auto packageName = object.Package().NameString();

		if (packageName == "None")
			packageName = object.NameString();

		if (packageName.empty())
			return packageName;

		std::vector<std::string> segments;
		std::stringstream stream(packageName.substr(1));
		std::string segment;

		while (std::getline(stream, segment, '/'))
			segments.push_back(segment);

		std::string name = segments.empty() ? packageName.substr(1) : segments.size() < 2 ? segments[0] : segments[1];

		std::ranges::replace_if(name, [](const unsigned char character) { return !std::isalnum(character) && character != '_'; }, '_');

		if (!name.empty() && std::isdigit(static_cast<unsigned char>(name.front())))
			name.insert(name.begin(), '_');

		return name;
	}

	std::string FunctionFlagsString(const uint32_t functionFlags)
	{
		if (functionFlags == 0)
			return "None";

		std::string flagsText;

		for (const auto& [flag, name] : functionFlagNames)
		{
			if (functionFlags & flag)
				flagsText += name;
		}

		if (!flagsText.empty())
			flagsText.pop_back();

		return flagsText;
	}

	bool IsBitField(const BoolProperty& property)
	{
		return property.FieldMask() != fullFieldMask && property.ByteMask() != 0;
	}

	int BitPosition(uint8_t byteMask)
	{
		const int shiftFour = !(byteMask & 0xF) << 2;
		byteMask >>= shiftFour;

		const int shiftTwo = !(byteMask & 0x3) << 1;
		byteMask >>= shiftTwo;

		const int shiftOne = !(byteMask & 0x1);

		const int correction = (byteMask >> shiftOne) & 1 ? 0 : -8;

		return shiftFour + shiftTwo + shiftOne + correction;
	}

	bool WriteWidePointerAsBytes(Reflection::Member& member)
	{
		const bool isPointer = member.type.kind == PropertyKind::ObjectProperty || member.type.kind == PropertyKind::ClassProperty;
		if (!isPointer || member.userEdited || member.isBit || member.arrayDim <= 0)
			return false;

		if (member.size == member.arrayDim * static_cast<int>(sizeof(uint64_t)))
			return false;

		member.type = Reflection::FieldType(false, PropertyKind::Int8Property, std::string(Reflection::BasicTypes::UnsignedChar));
		member.arrayDim = member.size;

		return true;
	}
}
