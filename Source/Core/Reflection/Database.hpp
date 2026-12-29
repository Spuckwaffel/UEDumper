#pragma once

#include "Core/Reflection/Package.hpp"
#include "Core/Base/EngineName.hpp"
#include "Core/Reflection/TypeInfo.hpp"

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Reflection
{
	inline constexpr int sparseContainerSize = 0x50;
	inline constexpr int compactContainerSize = 0x10;

	class Database
	{
	public:
		[[nodiscard]] std::vector<Package>& Packages() { return packages; }

		[[nodiscard]] const std::vector<Package>& Packages() const { return packages; }

		[[nodiscard]] const TypeInfo* FindType(const std::string& cppName) const;

		[[nodiscard]] Struct* FindStructByCppName(const std::string& cppName) const;

		[[nodiscard]] Enum* FindEnumByCppName(const std::string& cppName) const;

		[[nodiscard]] Struct* FindStruct(const std::string& fullName);

		[[nodiscard]] std::unordered_map<uint64_t, int> CustomExecCounts() const;

		[[nodiscard]] int ContainerSize() const;

		[[nodiscard]] bool HasCompactContainers() const { return ContainerSize() == compactContainerSize; }

		[[nodiscard]] const std::vector<std::string>& UnknownTypes() const { return unknownTypes; }

		void SetUnknownTypes(std::vector<std::string> types) { unknownTypes = std::move(types); }

		[[nodiscard]] const EngineName::Map<Struct>& OverridingStructs() const { return overridingStructs; }

		[[nodiscard]] const std::vector<Struct>& CustomStructs() const { return customStructs; }

		[[nodiscard]] const EngineName::Map<Struct>& OverridingStructMembers() const { return overridingStructMembers; }

		[[nodiscard]] EngineName::Map<Struct>& OverridingStructs() { return overridingStructs; }

		[[nodiscard]] std::vector<Struct>& CustomStructs() { return customStructs; }

		[[nodiscard]] std::vector<Enum>& CustomEnums() { return customEnums; }

		[[nodiscard]] EngineName::Map<Struct>& OverridingStructMembers() { return overridingStructMembers; }

		void OverrideStruct(const Struct& structure);

		void CreateStruct(const Struct& structure);

		void CreateEnum(const Enum& enumeration);

		void OverrideStructMembers(const Struct& structure);

		bool AddMember(Struct& structure, const Member& member);

		void AddMembersAndCook(Struct& structure, const std::vector<Member>& members);

		void Cook(Struct& structure);

		void Finish();

		void Clear();

	private:
		std::vector<Package> packages;
		std::unordered_map<std::string, TypeInfo> typeInfos;
		EngineName::Map<TypeInfo> typeInfosByEngineName;
		std::vector<std::string> unknownTypes;
		EngineName::Map<Struct> overridingStructs;
		std::vector<Struct> customStructs;
		std::vector<Enum> customEnums;
		EngineName::Map<Struct> overridingStructMembers;
	};
}
