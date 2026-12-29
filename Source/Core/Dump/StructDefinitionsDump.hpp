#pragma once

#include "Core/Reflection/Database.hpp"

#include <filesystem>

namespace StructDefinitionsDump
{
	[[nodiscard]] bool Generate(const Reflection::Database& database, const std::filesystem::path& directory);
}
