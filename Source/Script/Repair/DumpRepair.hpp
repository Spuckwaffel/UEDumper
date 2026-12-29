#pragma once

#include "Core/Dump/DumpProgress.hpp"
#include "Core/Engine/Engine.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Core/Repair/EngineChecks.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace DumpRepair
{
	struct Problem
	{
		std::string step;
		std::string message;
		std::vector<EngineCheck> checks;
		bool canContinueAnyway = false;
	};

	struct Fix
	{
		std::optional<std::string> script;
		std::optional<std::string> configChanges;
		bool reloadConfig = false;
		std::map<std::string, std::optional<int>> memberOffsets;
		std::map<std::string, std::optional<uint64_t>> globals;

		[[nodiscard]] bool IsEmpty() const { return !script && !configChanges && !reloadConfig && memberOffsets.empty() && globals.empty(); }
	};

	struct Result
	{
		std::unique_ptr<Engine> engine;
		std::optional<Problem> problem;
	};

	[[nodiscard]] Result SetUp(const Process& process, EngineSetup& setup, const std::filesystem::path& configDirectory, bool ignoreChecks = false, const DumpProgress* progress = nullptr);

	[[nodiscard]] std::string Test(const Process& process, const EngineSetup& setup, const std::filesystem::path& configDirectory, const Fix& fix);

	[[nodiscard]] std::expected<std::string, std::string> Apply(const Process& process, EngineSetup& setup, const std::filesystem::path& configDirectory, const Fix& fix);

	[[nodiscard]] std::string ScriptWarningsSince(int firstEntry);

	[[nodiscard]] std::string Describe(const Problem& problem);

	[[nodiscard]] std::string Report(const Process& process, const Problem& problem, const EngineSetup& setup, const std::filesystem::path& configDirectory);

	[[nodiscard]] std::string Prompt(const Process& process, const Problem& problem, const EngineSetup& setup, const std::filesystem::path& configDirectory, const std::string& serverAddress);
}
