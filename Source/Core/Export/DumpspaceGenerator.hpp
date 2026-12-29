#pragma once

#include "Core/Dump/DumpProgress.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Core/Reflection/Database.hpp"

#include <filesystem>

namespace DumpspaceGenerator
{
	bool Generate(const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& outputDirectory, const std::filesystem::path& decryptionScriptPath, DumpProgress& progress);
}
