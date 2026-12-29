#include "Core/Objects/UStruct.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Objects/UClass.hpp"

#include "Core/Properties/FField.hpp"
#include "Core/Properties/Property.hpp"

namespace
{
	constexpr int maximumChainLength = 100000;
}

UStruct UStruct::Super() const
{
	return UStruct(engine, ReadPointer(engine->Offsets().structure.superStruct));
}

UField UStruct::Children() const
{
	return UField(engine, ReadPointer(engine->Offsets().structure.children));
}

FField UStruct::ChildProperties() const
{
	return FField(engine, ReadPointer(engine->Offsets().structure.childProperties));
}

int32_t UStruct::PropertiesSize() const
{
	return ReadMember<int32_t>(engine->Offsets().structure.propertiesSize);
}

int32_t UStruct::MinAlignment() const
{
	return ReadMember<uint16_t>(engine->Offsets().structure.minAlignment);
}

std::vector<UField> UStruct::ChildFields() const
{
	std::vector<UField> fields;

	auto field = Children();

	for (int count = 0; field && count < maximumChainLength; count++)
	{
		fields.push_back(field);
		field = field.Next();
	}

	return fields;
}

std::vector<Property> UStruct::Properties() const
{
	std::vector<Property> properties;

	if (engine->UsesFieldProperties())
	{
		auto field = ChildProperties();

		for (int count = 0; field && count < maximumChainLength; count++)
		{
			properties.emplace_back(engine, field.Address(), PropertyFamily::FFieldBased);
			field = field.Next();
		}

		return properties;
	}

	for (const auto& field : ChildFields())
	{
		if (EngineName::EndsWith(field.Class().NameString(), "Property"))
			properties.emplace_back(engine, field.Address(), PropertyFamily::UObjectBased);
	}

	return properties;
}
