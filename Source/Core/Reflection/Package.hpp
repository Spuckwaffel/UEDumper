#pragma once

#include "Core/Reflection/Enum.hpp"
#include "Core/Reflection/Struct.hpp"

#include <set>
#include <string>
#include <vector>

namespace Reflection
{
	struct Package
	{
		std::string packageName;
		int index = 0;
		std::set<Package*> dependencyPackages;
		std::vector<Struct*> combinedStructsAndClasses;
		std::vector<Struct> structs;
		std::vector<Struct> classes;
		std::vector<Enum> enums;
		std::vector<Function*> functions;

		static bool Compare(const Package& first, const Package& second);

		bool operator==(const Package& other) const { return other.index == index; }
	};
}
