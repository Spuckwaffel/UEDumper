#pragma once

#include "Core/Engine/Engine.hpp"
#include "Core/Properties/PropertyKind.hpp"

#include <cstdint>
#include <string>

enum class PropertyFamily
{
	UObjectBased,
	FFieldBased,
};

class Property
{
public:
	Property() = default;

	Property(Engine* engine, const uint64_t address, const PropertyFamily family) : engine(engine), address(address), family(family) {}

	[[nodiscard]] uint64_t Address() const { return address; }

	[[nodiscard]] Engine* GetEngine() const { return engine; }

	[[nodiscard]] PropertyFamily Family() const { return family; }

	explicit operator bool() const { return engine && address; }

	[[nodiscard]] std::string Name() const;

	[[nodiscard]] std::string ClassName() const;

	[[nodiscard]] PropertyKind Kind() const;

	[[nodiscard]] int32_t ArrayDim() const { return ReadSizeField(Offsets().property.arrayDim); }

	[[nodiscard]] int32_t ElementSize() const { return ReadSizeField(Offsets().property.elementSize); }

	[[nodiscard]] uint64_t PropertyFlags() const { return ReadMember<uint64_t>(Offsets().property.propertyFlags); }

	[[nodiscard]] int32_t Offset() const { return ReadMember<int32_t>(Offsets().property.offset); }

	template <typename T>
	[[nodiscard]] T As() const
	{
		return T(engine, address, family);
	}

protected:
	[[nodiscard]] const PropertyFamilyOffsets& Offsets() const { return family == PropertyFamily::FFieldBased ? engine->Offsets().fProperties : engine->Offsets().uProperties; }

	template <typename T>
	[[nodiscard]] T ReadMember(const int& offset) const
	{
		if (!engine || !address || offset < 0)
			return T{};

		return engine->ReadMember<T>(address, offset);
	}

	[[nodiscard]] uint64_t ReadPointer(const int& offset) const { return ReadMember<uint64_t>(offset); }

	[[nodiscard]] int32_t ReadSizeField(const int& offset) const
	{
		if (Offsets().property.sizeFieldBytes == 2)
			return ReadMember<int16_t>(offset);

		return ReadMember<int32_t>(offset);
	}

	Engine* engine = nullptr;
	uint64_t address = 0;
	PropertyFamily family = PropertyFamily::FFieldBased;
};
