#pragma once

#include "Core/Reflection/Function.hpp"
#include "Core/Reflection/Member.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Reflection
{
	struct Package;

	struct Struct
	{
		Package* owningPackage = nullptr;
		bool isClass = false;
		uint64_t memoryAddress = 0;
		std::string fullName;
		std::string cppName;
		std::vector<std::string> superNames;
		std::vector<Struct*> supers;
		std::vector<Struct*> superOfOthers;
		bool inherited = false;
		int maxSize = 0;
		bool noFixedSize = false;
		int minAlignment = 0;
		int size = 0;
		int unknownCount = 0;
		std::vector<Member> definedMembers;
		std::vector<Member> undefinedMembers;
		std::vector<std::pair<bool, int>> cookedMembers;
		std::vector<Function> functions;

		[[nodiscard]] int InheritedSize() const { return supers.empty() ? 0 : supers.front()->maxSize; }

		[[nodiscard]] Member& CookedMember(const size_t index)
		{
			const auto& [isDefined, memberIndex] = cookedMembers[index];

			return isDefined ? definedMembers[memberIndex] : undefinedMembers[memberIndex];
		}

		[[nodiscard]] const Member& CookedMember(const size_t index) const
		{
			const auto& [isDefined, memberIndex] = cookedMembers[index];

			return isDefined ? definedMembers[memberIndex] : undefinedMembers[memberIndex];
		}

		bool operator==(const Struct& other) const { return other.fullName == fullName; }
	};
}
