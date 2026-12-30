#include "Core/Reflection/FieldType.hpp"

#include "Core/Reflection/BasicTypes.hpp"
#include "Core/Reflection/Struct.hpp"

#include <algorithm>
#include <cctype>

namespace Reflection
{
	namespace
	{
		bool IsResolved(const FieldType& type)
		{
			if (type.kind == PropertyKind::Unknown || (type.clickable && !type.info))
				return false;

			return std::ranges::all_of(type.subTypes, IsResolved);
		}

		bool IsTypedDelegate(const FieldType& type)
		{
			return type.IsDelegate() && !type.subTypes.empty() && std::ranges::all_of(type.subTypes, IsResolved);
		}

		bool NeedsElaboratedName(const FieldType& type, const bool addTypePrefix, const bool insideSignature)
		{
			if (!type.info)
				return false;

			if (type.kind == PropertyKind::ObjectProperty || type.kind == PropertyKind::ClassProperty)
				return addTypePrefix || insideSignature;

			if (type.kind == PropertyKind::InterfaceProperty)
				return insideSignature && type.subTypes.empty();

			const bool isGeneratedStruct = type.info->structure && !type.info->structure->fullName.starts_with("/Custom/");

			return insideSignature && type.kind == PropertyKind::StructProperty && isGeneratedStruct;
		}

		std::string TypeText(const FieldType& type, bool addTypePrefix, bool insideSignature);

		std::string DelegateText(const FieldType& type, const bool addTypePrefix)
		{
			std::string typeText = type.kind == PropertyKind::DelegateProperty ? "TDelegate<" : "TMulticastInlineDelegate<";
			typeText += TypeText(type.subTypes.front(), addTypePrefix, true) + "(";

			for (size_t index = 1; index < type.subTypes.size(); index++)
			{
				if (index > 1)
					typeText += ", ";

				typeText += TypeText(type.subTypes[index], addTypePrefix, true);

				if (type.subTypes[index].isReference)
					typeText += '&';
			}

			typeText += ")>";
			return typeText;
		}

		std::string TypeText(const FieldType& type, const bool addTypePrefix, const bool insideSignature)
		{
			if (IsTypedDelegate(type))
				return DelegateText(type, addTypePrefix);

			const size_t pointerSuffixStart = type.name.find_last_not_of('*') + 1;
			std::string typeText = MakeValidIdentifier(type.name.substr(0, pointerSuffixStart)) + type.name.substr(pointerSuffixStart);

			if (NeedsElaboratedName(type, addTypePrefix, insideSignature))
				typeText = (type.info->kind == TypeKind::Class ? "class " : "struct ") + typeText;

			if (type.subTypes.empty() || type.IsDelegate())
			{
				if (type.IsPointer())
					typeText += '*';

				return typeText;
			}

			typeText += '<';

			for (size_t index = 0; index < type.subTypes.size(); index++)
			{
				if (index > 0)
					typeText += ", ";

				typeText += TypeText(type.subTypes[index], addTypePrefix, insideSignature);
			}

			typeText += '>';
			return typeText;
		}
	}

	FieldType::FieldType(const bool clickable, const PropertyKind kind, std::string name, std::vector<FieldType> subTypes) : clickable(clickable), kind(kind), name(std::move(name)), subTypes(std::move(subTypes)) {}

	char FieldType::TypeShort() const
	{
		if (!clickable)
			return 'D';

		if (name.starts_with('U') || name.starts_with('A'))
			return 'C';

		if (name.starts_with('E'))
			return 'E';

		return 'S';
	}

	bool FieldType::IsPointer() const
	{
		return (kind == PropertyKind::ObjectProperty || kind == PropertyKind::ClassProperty) && clickable;
	}

	bool FieldType::IsDelegate() const
	{
		return kind == PropertyKind::DelegateProperty || kind == PropertyKind::MulticastDelegateProperty;
	}

	std::string FieldType::ToCpp(const bool addTypePrefix) const
	{
		return TypeText(*this, addTypePrefix, false);
	}

	std::string MakeValidIdentifier(const std::string& name)
	{
		if (BasicTypes::Size(name) != -1)
			return name;

		std::string identifier;
		identifier.reserve(name.size());

		for (const char character : name)
			identifier += character < 0 || !std::isalnum(static_cast<unsigned char>(character)) ? '_' : character;

		return identifier;
	}
}
