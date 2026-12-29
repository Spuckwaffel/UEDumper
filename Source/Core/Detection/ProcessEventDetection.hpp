#pragma once

#include <cstdint>
#include <optional>

class Engine;

namespace ProcessEventDetection
{
	[[nodiscard]] std::optional<int> FindIndex(Engine& engine);

	[[nodiscard]] std::optional<uint64_t> FunctionAt(Engine& engine, int index);
}
