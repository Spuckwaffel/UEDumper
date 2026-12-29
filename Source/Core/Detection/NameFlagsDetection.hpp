#pragma once

#include "Core/Engine/EngineConfig.hpp"
#include "Core/Engine/EngineVersion.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <vector>

namespace NameFlagsDetection
{
	void DetectNameFlags(const Process& process, const std::vector<uint64_t>& objects, int nameOffset, EngineConfig& config);
}
