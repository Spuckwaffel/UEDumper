#pragma once

#include "Core/NamePool/NameMap.hpp"
#include "Core/Reflection/Database.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <unordered_map>

namespace NameMatching
{
	struct Result
	{
		NameMap names;
		int matchedTypes = 0;
		int newNames = 0;
	};

	[[nodiscard]] std::expected<Result, std::string> Match(const Reflection::Database& database, const std::filesystem::path& referenceDirectory, const std::unordered_map<uint32_t, std::string>& resolvedNames, const NameMap& knownNames);
}
