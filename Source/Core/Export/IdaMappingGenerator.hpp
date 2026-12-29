#pragma once

#include "Core/Dump/DumpProgress.hpp"
#include "Core/Engine/Engine.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Core/Reflection/Database.hpp"

#include <filesystem>

namespace IdaMappingGenerator
{
	[[nodiscard]] std::filesystem::path OutputPath(const std::filesystem::path& outputDirectory);

	[[nodiscard]] bool Generate(const Reflection::Database& database, const EngineConfig& config, Engine* engine, const std::filesystem::path& outputDirectory, DumpProgress& progress);
}
