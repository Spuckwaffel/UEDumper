#include "Core/NamePool/NameMap.hpp"

#include <toml++/toml.hpp>

#include <format>
#include <fstream>

std::expected<NameMap, std::string> NameMapFile::Load(const std::filesystem::path& path)
{
	const auto parsed = toml::parse_file(path.string());

	if (!parsed)
		return std::unexpected(std::format("{}: {}", path.string(), parsed.error().description()));

	NameMap names;

	for (const auto& [key, node] : parsed.table())
	{
		const auto realName = node.value<std::string>();
		if (!realName)
			return std::unexpected(std::format("{}: \"{}\" has to be a string", path.string(), key.str()));

		names.emplace(std::string(key.str()), *realName);
	}

	return names;
}

bool NameMapFile::Save(const std::filesystem::path& path, const NameMap& names)
{
	toml::table table;

	for (const auto& [obfuscatedName, realName] : names)
		table.insert(obfuscatedName, realName);

	std::ofstream file(path);
	if (!file)
		return false;

	file << table << '\n';

	return static_cast<bool>(file);
}
