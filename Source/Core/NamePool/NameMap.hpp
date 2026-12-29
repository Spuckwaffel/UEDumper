#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <unordered_map>

using NameMap = std::unordered_map<std::string, std::string>;

namespace NameMapFile
{
	[[nodiscard]] std::expected<NameMap, std::string> Load(const std::filesystem::path& path);

	[[nodiscard]] bool Save(const std::filesystem::path& path, const NameMap& names);
}
