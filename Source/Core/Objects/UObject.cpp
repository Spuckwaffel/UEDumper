#include "Core/Objects/UObject.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Objects/UClass.hpp"

#include <vector>

namespace
{
	constexpr int maximumOuterDepth = 64;
	constexpr int maximumSuperDepth = 256;
}

uint64_t UObject::ReadPointer(const int& offset) const
{
	return ReadMember<uint64_t>(offset);
}

FName UObject::ReadName(const int& offset) const
{
	if (!engine || !address || offset < 0)
		return {};

	return engine->ReadName(address, offset);
}

int32_t UObject::Index() const
{
	return ReadMember<int32_t>(engine->Offsets().object.internalIndex);
}

uint32_t UObject::Flags() const
{
	return ReadMember<uint32_t>(engine->Offsets().object.objectFlags);
}

UClass UObject::Class() const
{
	return UClass(engine, ReadPointer(engine->Offsets().object.classPrivate));
}

UObject UObject::Outer() const
{
	return UObject(engine, ReadPointer(engine->Offsets().object.outerPrivate));
}

UObject UObject::Package() const
{
	UObject package = *this;

	for (int depth = 0; depth < maximumOuterDepth; depth++)
	{
		const auto outer = package.Outer();
		if (!outer)
			break;

		package = outer;
	}

	return package;
}

FName UObject::Name() const
{
	return ReadName(engine->Offsets().object.namePrivate);
}

std::string UObject::NameString() const
{
	if (!*this)
		return "None";

	return engine->Names().ToString(Name());
}

std::string UObject::PathName() const
{
	std::vector<std::string> names{ NameString() };

	auto outer = Outer();

	for (int depth = 0; outer && depth < maximumOuterDepth; depth++)
	{
		names.push_back(outer.NameString());
		outer = outer.Outer();
	}

	std::string path;

	for (auto name = names.rbegin(); name != names.rend(); ++name)
	{
		if (!path.empty())
			path += '.';

		path += *name;
	}

	return path;
}

std::string UObject::FullName() const
{
	if (!*this)
		return "None";

	return Class().NameString() + " " + PathName();
}

bool UObject::IsA(const UClass& baseClass) const
{
	auto currentClass = static_cast<UStruct>(Class());

	for (int depth = 0; currentClass && depth < maximumSuperDepth; depth++)
	{
		if (currentClass == baseClass)
			return true;

		currentClass = currentClass.Super();
	}

	return false;
}

bool UObject::IsA(const std::string_view className) const
{
	auto currentClass = static_cast<UStruct>(Class());

	for (int depth = 0; currentClass && depth < maximumSuperDepth; depth++)
	{
		if (EngineName::Equals(currentClass.NameString(), className))
			return true;

		currentClass = currentClass.Super();
	}

	return false;
}
