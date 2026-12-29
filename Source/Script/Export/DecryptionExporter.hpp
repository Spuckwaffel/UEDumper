#pragma once

#include "Core/Engine/EngineConfig.hpp"
#include "Core/Export/DecryptionWriter.hpp"
#include "Core/Export/Languages/Language.hpp"

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace DecryptionExporter
{
	[[nodiscard]] std::expected<DecryptionWriter::DecryptionCode, std::string> Translate(std::string_view source, const std::vector<std::string>& memberHookNames, Language language = Language::Cpp);

	[[nodiscard]] std::expected<DecryptionWriter::DecryptionCode, std::string> TranslateForConfig(const EngineConfig& config, const std::filesystem::path& configDirectory, Language language = Language::Cpp);
}
