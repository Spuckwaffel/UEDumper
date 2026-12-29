#pragma once

#include "Core/Dump/DumpProgress.hpp"
#include "Core/Engine/Engine.hpp"

#include <filesystem>

namespace ObjectDump
{
	[[nodiscard]] bool Generate(Engine& engine, const std::filesystem::path& directory, DumpProgress& progress);
}
