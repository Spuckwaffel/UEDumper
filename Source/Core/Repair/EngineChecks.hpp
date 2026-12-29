#pragma once

#include "Core/Dump/DumpProgress.hpp"
#include "Core/Engine/Engine.hpp"

#include <string>
#include <vector>

struct EngineCheck
{
	enum class State
	{
		Passed,
		Warning,
		Failed,
		Skipped,
	};

	std::string name;
	State state = State::Skipped;
	std::string summary;
	std::vector<std::string> evidence;
	std::vector<std::string> suspects;
};

namespace EngineChecks
{
	[[nodiscard]] std::vector<EngineCheck> Run(Engine& engine, const DumpProgress* progress = nullptr);

	[[nodiscard]] const EngineCheck* FirstFailure(const std::vector<EngineCheck>& checks);

	[[nodiscard]] std::string Describe(const std::vector<EngineCheck>& checks);
}
