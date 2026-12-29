#pragma once

#include "Core/Engine/Decryption.hpp"
#include "Core/Layout/MemberOffsets.hpp"
#include "Core/NamePool/NamePool.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace MemberDetection
{
	struct Result
	{
		std::map<std::string, int> changed;
		std::vector<std::string> notFound;
		std::map<std::string, int> measured;
		bool objectsRecognized = true;
		bool usesFieldProperties = false;
		std::optional<bool> shortPropertySizes;
		std::optional<bool> doubleVectors;
		std::optional<bool> separateEnumValues;
		bool fieldClassVtable = false;
	};

	[[nodiscard]] Result Run(const Process& process, const std::vector<uint64_t>& objects, NamePool& names, bool fieldBased, const std::set<std::string>& skipped, MemberOffsets& offsets, const Decryption* decryption);
}
