#pragma once

#include "Core/Dump/DumpProgress.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Core/Export/ExportOptions.hpp"
#include "Core/Export/Languages/Language.hpp"
#include "Core/Export/MdkGenerator.hpp"
#include "Core/Reflection/Database.hpp"

#include <expected>
#include <filesystem>
#include <string>

namespace LanguageGenerator
{
	std::expected<void, std::string> GenerateSdk(const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& outputDirectory, Language language, const ExportOptions& options, DumpProgress& progress);

	std::expected<void, std::string> GenerateMdk(
		const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& outputDirectory, Language language, const MdkGenerator::TestTarget& target, const ExportOptions& options, DumpProgress& progress);
}
