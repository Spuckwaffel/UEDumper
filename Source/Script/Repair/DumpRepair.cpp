#include "Script/Repair/DumpRepair.hpp"

#include "Core/Base/Logger.hpp"
#include "Script/DecryptionScript.hpp"

#include <chrono>
#include <format>
#include <fstream>
#include <iterator>
#include <utility>

namespace
{
	constexpr const char* logOrigin = "REPAIR";

	std::filesystem::path GeneratedScriptPath(const Process& process)
	{
		return std::filesystem::path("Decryption") / (std::filesystem::path(process.Name()).stem().string() + ".Repair.lua");
	}

	std::string ReadText(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);

		return std::string(std::istreambuf_iterator<char>(file), {});
	}

	bool WriteText(const std::filesystem::path& path, const std::string& text)
	{
		std::error_code errorCode;
		std::filesystem::create_directories(path.parent_path(), errorCode);

		std::ofstream file(path, std::ios::binary);
		file.write(text.data(), static_cast<std::streamsize>(text.size()));
		file.close();

		return static_cast<bool>(file);
	}

	std::expected<void, std::string> ApplyConfig(EngineSetup& setup, const std::filesystem::path& configDirectory, const DumpRepair::Fix& fix)
	{
		auto config = setup.config;

		if (fix.reloadConfig)
		{
			if (setup.configPath.empty())
				return std::unexpected("This dump has no engine config file to load");

			auto loaded = EngineConfig::Load(setup.configPath);
			if (!loaded)
				return std::unexpected("Couldn't load the engine config: " + loaded.error());

			config = std::move(*loaded);
		}

		if (fix.configChanges)
		{
			auto changed = config.WithChanges(*fix.configChanges, configDirectory);
			if (!changed)
				return std::unexpected("The config change isn't valid: " + changed.error());

			config = std::move(*changed);
		}

		for (const auto& [memberPath, offset] : fix.memberOffsets)
		{
			if (offset)
				config.memberOffsetOverrides[memberPath] = *offset;
			else
				config.memberOffsetOverrides.erase(memberPath);
		}

		for (const auto& [name, rva] : fix.globals)
			config.SetOffsetRva(name, rva.value_or(0));

		config.detectionDone = false;
		setup.config = std::move(config);

		if (fix.reloadConfig || fix.configChanges)
			setup.versionDetected = false;

		return {};
	}
}

namespace DumpRepair
{
	Result SetUp(const Process& process, EngineSetup& setup, const std::filesystem::path& configDirectory, const bool ignoreChecks, const DumpProgress* progress)
	{
		setup.step = "Loading the decryption script";

		if (!setup.config.decryptionScript.empty())
			DumpProgress::ReportStep(setup.step);

		auto decryption = DecryptionScript::Load(setup.config, configDirectory, [&process]() { return &process; });

		if (!decryption)
			return { nullptr, Problem{ setup.step, decryption.error() } };

		auto engine = Engine::Create(process, setup.config, std::move(*decryption), std::nullopt, &setup);

		if (!engine)
			return { nullptr, Problem{ setup.step, engine.error() } };

		setup.config = (*engine)->Config();
		setup.step = "Checking the setup";
		DumpProgress::ReportStep(setup.step);

		auto checks = EngineChecks::Run(**engine, progress);
		const auto* failure = EngineChecks::FirstFailure(checks);

		for (const auto& check : checks)
		{
			if (check.state == EngineCheck::State::Warning)
				Logger::Log(LogLevel::Warning, logOrigin, "%s: %s", check.name.c_str(), check.summary.c_str());
		}

		if (!failure)
			return { std::move(*engine), std::nullopt };

		if (ignoreChecks)
		{
			Logger::Log(LogLevel::Warning, logOrigin, "Continuing although a check failed: %s: %s", failure->name.c_str(), failure->summary.c_str());
			return { std::move(*engine), std::nullopt };
		}

		setup.config.detectionDone = false;

		const auto message = std::format("{}: {}.", failure->name, failure->summary);

		return { std::move(*engine), Problem{ setup.step, message, std::move(checks), true } };
	}

	std::string ScriptWarningsSince(const int firstEntry)
	{
		std::string text;

		for (const auto& entry : Logger::GetEntries(firstEntry, Logger::GetEntryCount() - firstEntry))
		{
			if (entry.origin == "DECRYPTION" && entry.level != LogLevel::Info)
				text += entry.message + "\n";
		}

		return text.empty() ? text : "\nProblems in the script:\n" + text;
	}

	std::string Test(const Process& process, const EngineSetup& setup, const std::filesystem::path& configDirectory, const Fix& fix)
	{
		auto candidate = setup;

		const auto configured = ApplyConfig(candidate, configDirectory, fix);
		if (!configured)
			return "FAILED: " + configured.error() + ". Nothing was changed.\n";

		std::filesystem::path temporaryScript;

		if (fix.script)
		{
			const auto uniqueNumber = std::chrono::steady_clock::now().time_since_epoch().count();
			temporaryScript = std::filesystem::temp_directory_path() / std::format("UEDumper-Repair-{}.lua", uniqueNumber);

			if (!WriteText(temporaryScript, *fix.script))
				return "FAILED: couldn't write " + temporaryScript.string() + "\n";

			candidate.config.decryptionScript = temporaryScript.string();
		}

		const int firstLogEntry = Logger::GetEntryCount();
		const auto result = SetUp(process, candidate, configDirectory);
		const auto warnings = ScriptWarningsSince(firstLogEntry);

		if (!temporaryScript.empty())
		{
			std::error_code errorCode;
			std::filesystem::remove(temporaryScript, errorCode);
		}

		if (!result.problem)
			return "PASSED: every required check passes with this fix. Use apply_fix with the same arguments to save it and continue the dump.\n\n" + EngineChecks::Describe(EngineChecks::Run(*result.engine)) + warnings;

		return "FAILED: this fix isn't enough yet. Nothing was changed.\n\n" + Describe(*result.problem) + warnings;
	}

	std::expected<std::string, std::string> Apply(const Process& process, EngineSetup& setup, const std::filesystem::path& configDirectory, const Fix& fix)
	{
		auto repaired = setup;

		const auto configured = ApplyConfig(repaired, configDirectory, fix);
		if (!configured)
			return std::unexpected(configured.error() + ". Nothing was changed.");

		std::string summary;

		if (fix.script)
		{
			const auto relativePath = GeneratedScriptPath(process);
			const auto path = configDirectory / relativePath;

			if (!WriteText(path, *fix.script))
				return std::unexpected("Couldn't write " + path.string());

			repaired.config.decryptionScript = relativePath.generic_string();
			summary += "Saved the decryption script to " + path.string() + "\n";
		}

		setup = std::move(repaired);

		if (fix.reloadConfig)
			summary += "Loaded " + setup.configPath.string() + "\n";

		if (fix.configChanges)
			summary += "Changed the engine config\n";

		if (!fix.memberOffsets.empty() || !fix.globals.empty())
			summary += std::format("Changed {} member offsets and {} addresses\n", fix.memberOffsets.size(), fix.globals.size());

		return summary;
	}

	std::string Describe(const Problem& problem)
	{
		return std::format("Step: {}\nProblem: {}\n{}", problem.step, problem.message, problem.checks.empty() ? std::string() : "\nChecks:\n" + EngineChecks::Describe(problem.checks));
	}

	std::string Report(const Process& process, const Problem& problem, const EngineSetup& setup, const std::filesystem::path& configDirectory)
	{
		const auto& config = setup.config;
		const auto& module = process.MainModule();

		auto text = "The dump is paused. The game stays attached, and everything found so far is kept.\n\n" + Describe(problem);

		text += std::format("\nGame: {} (PID {}), {} at 0x{:X}, size 0x{:X}, engine {}\n", process.Name(), process.Id(), module.name, module.baseAddress, module.size, config.VersionName());

		for (const auto* name : { "GNames", "GObjects", "GWorld", "GEngine", "ProcessEvent" })
		{
			const auto rva = Engine::ResolveRva(config, &process, name);
			text += rva ? std::format("{}: +0x{:X}\n", name, rva) : std::format("{}: not found\n", name);
		}

		text += std::format("\nEngine config: {}\n\n{}\n", setup.configPath.empty() ? "not saved to a file" : setup.configPath.string(), config.ToToml());

		if (config.decryptionScript.empty())
		{
			text += "Decryption script: none\n";
		}
		else
		{
			const auto path = DecryptionScript::ResolvePath(config.decryptionScript, configDirectory);
			text += std::format("Decryption script: {}\n\n{}\n", path.string(), ReadText(path));
		}

		return text;
	}

	std::string Prompt(const Process& process, const Problem& problem, const EngineSetup& setup, const std::filesystem::path& configDirectory, const std::string& serverAddress)
	{
		auto text = std::format("Repair a paused UEDumper dump of the Unreal Engine game {}. UEDumper reads the running game from outside and stays attached to it.\n\n", process.Name());

		text += std::format("Connection\n"
							"UEDumper's MCP server is at {} (Streamable HTTP). If you don't have its tools, tell me to connect it and stop. In Claude Code that is:\n"
							"claude mcp add --transport http uedumper {}\n\n",
			serverAddress, serverAddress);

		text += "What to do\n"
				"1. Call get_dump_status. It has the current state, which may be newer than the report below, and explains how decryption scripts are written.\n"
				"2. Find the cause. The failed check names the likely member or address. Compare the raw values, then use find_strings, find_references and disassemble "
				"to find the game code that reads the value, and work out the formula or offset from it. read_memory and run_lua read the memory itself.\n"
				"3. Try it with test_fix. It changes nothing, so test as often as you need. member_offsets, globals and script cover most fixes; config changes any other "
				"engine config setting, such as the name pool and object array layouts or the engine version.\n"
				"4. When test_fix passes, call apply_fix with the same arguments. It saves the fix and continues the dump. If only a later check fails now, "
				"the fix was right: keep it and work on the next problem.\n"
				"5. Call get_dump_status until the dump is finished. If it paused again, start over at step 1.\n\n";

		text += "Rules\n"
				"- Take formulas, keys and offsets from the game's code or memory, don't guess them.\n"
				"- A script replaces the whole current script, so keep the hooks that already work.\n"
				"- Only read the game's memory, never write to it.\n"
				"- Ask me before you skip a failed check with continue_dump and ignore_problem.\n"
				"- At the end, tell me what was wrong, what you changed and how you know it is right. If you can't solve it, say what you found and what is missing.\n\n";

		return text + "Report\n" + Report(process, problem, setup, configDirectory);
	}
}
