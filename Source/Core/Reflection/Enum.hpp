#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Reflection
{
	struct Package;

	struct Enum
	{
		Package* owningPackage = nullptr;
		uint64_t memoryAddress = 0;
		std::string fullName;
		std::string cppName;
		std::string type;
		int size = 0;
		std::vector<std::pair<std::string, int64_t>> members;

		bool operator==(const Enum& other) const { return other.fullName == fullName; }
	};
}
