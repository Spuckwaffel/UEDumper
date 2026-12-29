#pragma once

#include "Core/Engine/Engine.hpp"
#include "Core/NamePool/FName.hpp"

#include <cstdint>
#include <string>
#include <string_view>

class UClass;

class UObject
{
public:
	UObject() = default;

	UObject(Engine* engine, const uint64_t address) : engine(engine), address(address) {}

	[[nodiscard]] uint64_t Address() const { return address; }

	explicit operator bool() const { return engine && address; }

	bool operator==(const UObject& other) const { return address == other.address; }

	[[nodiscard]] int32_t Index() const;

	[[nodiscard]] uint32_t Flags() const;

	[[nodiscard]] UClass Class() const;

	[[nodiscard]] UObject Outer() const;

	[[nodiscard]] UObject Package() const;

	[[nodiscard]] FName Name() const;

	[[nodiscard]] std::string NameString() const;

	[[nodiscard]] std::string PathName() const;

	[[nodiscard]] std::string FullName() const;

	[[nodiscard]] bool IsA(const UClass& baseClass) const;

	[[nodiscard]] bool IsA(std::string_view className) const;

	template <typename T>
	[[nodiscard]] T As() const
	{
		return T(engine, address);
	}

protected:
	template <typename T>
	[[nodiscard]] T ReadMember(const int& offset) const;

	[[nodiscard]] uint64_t ReadPointer(const int& offset) const;

	[[nodiscard]] FName ReadName(const int& offset) const;

	Engine* engine = nullptr;
	uint64_t address = 0;
};

template <typename T>
T UObject::ReadMember(const int& offset) const
{
	if (!engine || !address || offset < 0)
		return T{};

	return engine->ReadMember<T>(address, offset);
}
