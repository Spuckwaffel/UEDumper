#pragma once

#include "Core/Engine/EngineConfig.hpp"
#include "Core/Export/Languages/Language.hpp"
#include "Core/Export/MdkGenerator.hpp"
#include "Core/Export/SdkGenerator.hpp"

#include <expected>
#include <filesystem>
#include <string>

class Engine;
class Process;

namespace ExportTargets
{
	[[nodiscard]] std::expected<MdkGenerator::TestTarget, std::string> Mdk(const EngineConfig& config, const Process* process, const std::filesystem::path& configDirectory, Language language = Language::Cpp);

	[[nodiscard]] std::expected<SdkGenerator::RuntimeTarget, std::string> InternalSdk(const EngineConfig& config, Engine* engine, const std::filesystem::path& configDirectory);
}
