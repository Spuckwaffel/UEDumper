#pragma once

#include "Core/Engine/Decryption.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <expected>
#include <string>

namespace LayoutDetection
{
	std::expected<std::string, std::string> Run(const Process& process, uint64_t gNames, uint64_t gObjects, EngineConfig& config, const Decryption* decryption = nullptr);
}
