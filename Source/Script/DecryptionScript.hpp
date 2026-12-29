#pragma once

#include "Core/Engine/Decryption.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Script/ScriptEngine.hpp"

#include <expected>
#include <filesystem>
#include <memory>
#include <string>

namespace DecryptionScript
{
	[[nodiscard]] std::filesystem::path ResolvePath(const std::string& script, const std::filesystem::path& configDirectory);

	[[nodiscard]] std::expected<std::shared_ptr<Decryption>, std::string> Load(const EngineConfig& config, const std::filesystem::path& configDirectory, ScriptEngine::ProcessProvider processProvider);
}
