#pragma once

#include "Core/Dump/DumpProgress.hpp"
#include "Core/Engine/Engine.hpp"
#include "Core/Reflection/Database.hpp"

namespace PackageGenerator
{
	[[nodiscard]] bool Generate(Engine& engine, Reflection::Database& database, DumpProgress& progress);
}
