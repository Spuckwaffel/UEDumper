#pragma once

#include "Core/Dump/DumpProgress.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>

namespace NameDump
{
	[[nodiscard]] bool Generate(const std::unordered_map<uint32_t, std::string>& names, const std::filesystem::path& directory, DumpProgress& progress);
}
