#pragma once

#include "Core/Engine/EngineConfig.hpp"
#include "Core/Reflection/Database.hpp"

#include <string>
#include <vector>

namespace BasicType
{
	struct DefinedStruct
	{
		std::string name;
		std::string definition;
	};

	[[nodiscard]] int TextSize(const Reflection::Database& database);

	[[nodiscard]] int LazyObjectPtrSize(const Reflection::Database& database);

	[[nodiscard]] int SoftObjectPtrSize(const Reflection::Database& database);

	[[nodiscard]] std::vector<DefinedStruct> Definitions(const EngineConfig& config, bool withRuntime, int textSize, int lazyObjectPtrSize, int softObjectPtrSize, bool compactContainers);
}
