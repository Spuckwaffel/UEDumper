#pragma once

#include "Core/Engine/EngineVersion.hpp"
#include "Core/System/Process.hpp"

#include <expected>
#include <string>

namespace VersionDetection
{
	[[nodiscard]] std::expected<EngineVersion, std::string> Run(const Process& process);
}
