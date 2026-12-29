#include "Core/Base/Logger.hpp"
#include "Core/Base/Platform.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/Code/CodeReport.hpp"
#include "Core/Code/CodeSearch.hpp"
#include "Core/Dump/NameDump.hpp"
#include "Core/Dump/NameMatching.hpp"
#include "Core/Dump/ObjectDump.hpp"
#include "Core/Dump/VTableDump.hpp"
#include "Core/Export/IdaMappingGenerator.hpp"
#include "Core/Export/Languages/LanguageGenerator.hpp"
#include "Core/Dump/PackageGenerator.hpp"
#include "Core/Detection/OffsetFinder.hpp"
#include "Core/Dumpspace/DumpspaceConfigs.hpp"
#include "Core/Engine/Engine.hpp"
#include "Core/Export/DumpspaceGenerator.hpp"
#include "Core/Export/ExportOptions.hpp"
#include "Core/Export/FeatureFlags.hpp"
#include "Core/Export/MdkGenerator.hpp"
#include "Core/Export/SdkGenerator.hpp"
#include "Core/Project/ProjectFile.hpp"
#include "Core/System/MemoryProvider.hpp"
#include "Core/System/Process.hpp"
#include "Script/DecryptionScript.hpp"
#include "Script/Export/CppExporter.hpp"
#include "Script/Export/ExportTargets.hpp"
#include "Script/Repair/DumpRepair.hpp"
#include "Script/ScriptEngine.hpp"
#include "Mcp/McpServer.hpp"
#include "Mcp/McpTools.hpp"

#if UEDUMPER_WINDOWS
#include <windows.h>
#endif

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace
{
	constexpr int exitSuccess = 0;
	constexpr int exitUsage = 1;
	constexpr int exitFailure = 2;

	constexpr uint16_t defaultRepairPort = 8765;

	constexpr const char* usageText = R"(Usage: UEDumperCLI <command> [options]

Commands:
  processes                 List running processes
  dump                      Attach to a game, dump it and write the requested files
  generate                  Write files from a saved project (.uedproj) without the game
  strings                   Find text in the game and the code that uses it
  disassemble               Print the assembly of a function or address
  references                Find the code and data that use an address
  run-lua                   Run a Lua script against the game with the dumped types
  export-lua                Translate a Lua script into C++ for the MDK and the internal SDK
  download-config           List the engine configs on Dumpspace, or save one into Configs
  find-offsets              Search the game for GNames, GObjects, GWorld, GEngine, ProcessEvent and DrawTransition
  map-names                 Restore obfuscated names by matching the dump against an older dump with real names

Common options:
  --sdk                     Write the SDK (functions as comments)
  --internal-sdk            Write the internal SDK project (callable functions through ProcessEvent)
  --mdk                     Write the MDK project
  --dumpspace               Write the Dumpspace files
  --names                   Write the FName dump
  --objects                 Write the GObjects dump (needs the running game, so not with generate)
  --vtables                 Write the vtable dump (needs the running game, so not with generate)
  --idmap                   Write the IDA mappings (IDAMappings/mappings.idmap; vtables need the running game)
  --all                     Write all of the above
  --language LANGUAGE       Language of the SDK and MDK: cpp (default), rust, csharp or lua. The internal SDK
                            is always C++. Each language gets its own folder, like MDK-Rust
  --no-size-asserts         Leave the size static_asserts out of the SDK and internal SDK
  --no-offset-asserts       Leave the member offset static_asserts out of the SDK and internal SDK
  --no-type-comments        Leave out the comments with each type's path and size (SDK, internal SDK, MDK)
  --no-offset-comments      Leave out the offset comment after each member (SDK, internal SDK)
  --no-function-comments    Leave out the functions written as comments (SDK, MDK)
  --output DIR              Folder for the generated files (default: Projects/<name> next to UEDumperCLI)
  --memory-provider HOST:PORT
                            Read and write game memory through a memory provider server instead of the
                            operating system (see Docs/MemoryProvider.md)
  --verbose                 Print every log message
  -h, --help                Show this help
  --version                 Show the version

processes:
  --filter TEXT             Only list processes whose name contains TEXT

dump:
  --process NAME|PID        Executable name, or a PID in decimal or 0x hex (required)
  --project NAME            Project name (default: the executable name)
  --config FILE             Engine config (default: Configs/<executable>.toml next to UEDumperCLI)
  --engine-version X.Y|auto Engine version, overrides the config; auto detects it in the game and
                            finds the member offsets, X.Y uses that version's layout
  --gobjects RVA            GObjects RVA, overrides the config
  --gnames RVA              GNames RVA, overrides the config
  --gworld RVA              GWorld RVA, overrides the config
  --gengine RVA             GEngine RVA, overrides the config
  --save-config             Write the config with the overrides and the found offsets back to the config file
  --no-save                 Don't write <name>.uedproj
  --repair [PORT]           When the dump can't go on, keep the game attached and wait for a fix through the MCP
                            server on this port (default 8765), then continue (see Docs/Repair.md)
  --ignore-checks           Go on when a check of the engine setup fails
  GNames, GObjects, GWorld, GEngine, ProcessEvent and DrawTransition that neither the config nor an option sets are searched for in the game.

generate:
  --project FILE            Saved project file (.uedproj) (required)

strings:
  --process NAME|PID        Game to search (required)
  --text TEXT               Part of the string, not case-sensitive (required)
  --limit N                 Most strings to print (default 50)

disassemble:
  --process NAME|PID        Game to read (required)
  --address ADDRESS         A number, or +RVA from the main module (required)
  --count N                 Number of instructions (default: the whole function around the address)

references:
  --process NAME|PID        Game to search (required)
  --address ADDRESS         A number, or +RVA from the main module (required)
  --limit N                 Most references to print (default 100)

run-lua:
  --process NAME|PID        Game to run against (required)
  --script FILE             Lua script (required)
  --project FILE            Use the types of a saved project instead of dumping first
  --config, --engine-version, --gobjects, --gnames, --gworld, --gengine as for dump

export-lua:
  --project FILE            Saved project file (.uedproj) (required)
  --script FILE             Lua script (required)
  --mdk, --internal-sdk     Targets (default: both), written to MDK/Scripts and InternalSDK/Scripts
  --output DIR              Folder holding MDK and InternalSDK (default: the project's folder)

find-offsets:
  --process NAME|PID        Game to search (required)
  --config, --engine-version as for dump
  --save-config             Write the found offsets into the config

map-names:
  --process NAME|PID        Game to dump (required)
  --reference DIR           Dumpspace files of an older dump that still has the real names (ClassesInfo.json,
                            StructsInfo.json, FunctionsInfo.json), or the folder holding their Dumpspace folder (required)
  --output FILE             Name map to write (default: Configs/Names/<executable>.toml)
  --save-config             Point the config's [Names] Map at the written name map
  --config, --engine-version, --gobjects, --gnames, --gworld, --gengine as for dump

download-config:
  --game NAME               Game to download the config of; without it, the configs are listed
  --platform NAME           Platform (Steam, Epic, ...) when the game has configs for several
  --process NAME|PID        Name the config after this running game's executable
  --executable NAME         Or name it after this executable, such as Discovery-d.exe
  --filter TEXT             Only list games whose name contains TEXT
)";

	struct Outputs
	{
		bool sdk = false;
		bool internalSdk = false;
		bool mdk = false;
		bool dumpspace = false;
		bool names = false;
		bool objects = false;
		bool idaMappings = false;
		bool vtables = false;

		[[nodiscard]] bool Any() const { return sdk || internalSdk || mdk || dumpspace || names || objects || idaMappings || vtables; }
	};

	struct Options
	{
		std::string command;
		std::string process;
		std::string project;
		std::string filter;
		std::string game;
		std::string platform;
		std::string executable;
		std::string memoryProvider;
		std::filesystem::path configPath;
		std::filesystem::path outputDirectory;
		std::filesystem::path scriptPath;
		std::filesystem::path referencePath;
		std::optional<EngineVersion> engineVersion;
		bool autoEngineVersion = false;
		std::optional<uint64_t> gObjectsRva;
		std::optional<uint64_t> gNamesRva;
		std::optional<uint64_t> gWorldRva;
		std::optional<uint64_t> gEngineRva;
		bool saveConfig = false;
		bool saveProject = true;
		std::optional<uint16_t> repairPort;
		bool ignoreChecks = false;
		std::string searchText;
		std::string searchAddress;
		std::optional<uint64_t> searchLimit;
		bool verbose = false;
		bool allOutputs = false;
		Outputs outputs;
		ExportOptions exportOptions;
		Language language = Language::Cpp;
	};

	struct RepairOptions
	{
		std::optional<uint16_t> port;
		bool ignoreChecks = true;
	};

	std::filesystem::path ExecutableDirectory()
	{
#if UEDUMPER_WINDOWS
		std::wstring path(MAX_PATH, L'\0');

		const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
		path.resize(length);

		return std::filesystem::path(path).parent_path();
#else
		std::error_code errorCode;

		return std::filesystem::canonical("/proc/self/exe", errorCode).parent_path();
#endif
	}

	std::optional<uint64_t> ParseNumber(std::string_view text)
	{
		int base = 10;

		if (text.starts_with("0x") || text.starts_with("0X"))
		{
			text.remove_prefix(2);
			base = 16;
		}

		uint64_t value = 0;
		const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);

		if (error != std::errc() || end != text.data() + text.size() || text.empty())
			return std::nullopt;

		return value;
	}

	std::optional<Options> ParseArguments(const std::vector<std::string_view>& arguments, std::string& error)
	{
		Options options;

		if (arguments.empty())
		{
			error = "No command given.";
			return std::nullopt;
		}

		options.command = arguments.front();

		for (size_t index = 1; index < arguments.size(); index++)
		{
			const auto argument = arguments[index];

			const auto nextValue = [&]() -> std::optional<std::string_view>
			{
				if (index + 1 >= arguments.size())
				{
					error = std::format("{} needs a value.", argument);
					return std::nullopt;
				}

				return arguments[++index];
			};

			const auto nextRva = [&]() -> std::optional<uint64_t>
			{
				const auto value = nextValue();
				if (!value)
					return std::nullopt;

				const auto number = ParseNumber(*value);
				if (!number)
					error = std::format("{} has to be a number, like 0x4B08490.", argument);

				return number;
			};

			if (argument == "--sdk")
			{
				options.outputs.sdk = true;
			}
			else if (argument == "--internal-sdk")
			{
				options.outputs.internalSdk = true;
			}
			else if (argument == "--mdk")
			{
				options.outputs.mdk = true;
			}
			else if (argument == "--language")
			{
				const auto value = nextValue();
				if (!value)
					return std::nullopt;

				const auto language = Languages::FromKey(*value);

				if (!language)
				{
					error = std::format("Unknown language \"{}\". Use cpp, rust, csharp or lua.", *value);
					return std::nullopt;
				}

				options.language = *language;
			}
			else if (argument == "--dumpspace")
			{
				options.outputs.dumpspace = true;
			}
			else if (argument == "--names")
			{
				options.outputs.names = true;
			}
			else if (argument == "--objects")
			{
				options.outputs.objects = true;
			}
			else if (argument == "--vtables")
			{
				options.outputs.vtables = true;
			}
			else if (argument == "--idmap")
			{
				options.outputs.idaMappings = true;
			}
			else if (argument == "--all")
			{
				options.outputs = { true, true, true, true, true, true, true, true };
				options.allOutputs = true;
			}
			else if (argument == "--no-size-asserts")
			{
				options.exportOptions.sizeAsserts = false;
			}
			else if (argument == "--no-offset-asserts")
			{
				options.exportOptions.offsetAsserts = false;
			}
			else if (argument == "--no-type-comments")
			{
				options.exportOptions.typeComments = false;
			}
			else if (argument == "--no-offset-comments")
			{
				options.exportOptions.offsetComments = false;
			}
			else if (argument == "--no-function-comments")
			{
				options.exportOptions.functionComments = false;
			}
			else if (argument == "--verbose")
			{
				options.verbose = true;
			}
			else if (argument == "--save-config")
			{
				options.saveConfig = true;
			}
			else if (argument == "--no-save")
			{
				options.saveProject = false;
			}
			else if (argument == "--repair")
			{
				options.repairPort = defaultRepairPort;

				const auto port = index + 1 < arguments.size() ? ParseNumber(arguments[index + 1]) : std::nullopt;

				if (port)
				{
					if (*port == 0 || *port > std::numeric_limits<uint16_t>::max())
					{
						error = "--repair takes a port between 1 and 65535.";
						return std::nullopt;
					}

					options.repairPort = static_cast<uint16_t>(*port);
					index++;
				}
			}
			else if (argument == "--ignore-checks")
			{
				options.ignoreChecks = true;
			}
			else if (argument == "--text" || argument == "--address")
			{
				const auto value = nextValue();
				if (!value)
					return std::nullopt;

				(argument == "--text" ? options.searchText : options.searchAddress) = *value;
			}
			else if (argument == "--limit" || argument == "--count")
			{
				const auto value = nextValue();
				if (!value)
					return std::nullopt;

				options.searchLimit = ParseNumber(*value);

				if (!options.searchLimit || *options.searchLimit == 0)
				{
					error = std::format("{} has to be a positive number.", argument);
					return std::nullopt;
				}
			}
			else if (argument == "--process" || argument == "--project" || argument == "--filter" || argument == "--config" || argument == "--output" || argument == "--engine-version" || argument == "--script" || argument == "--game" ||
					 argument == "--platform" || argument == "--executable" || argument == "--memory-provider" || argument == "--reference")
			{
				const auto value = nextValue();
				if (!value)
					return std::nullopt;

				if (argument == "--process")
					options.process = *value;
				else if (argument == "--project")
					options.project = *value;
				else if (argument == "--filter")
					options.filter = *value;
				else if (argument == "--config")
					options.configPath = std::filesystem::path(*value);
				else if (argument == "--output")
					options.outputDirectory = std::filesystem::path(*value);
				else if (argument == "--script")
					options.scriptPath = std::filesystem::path(*value);
				else if (argument == "--reference")
					options.referencePath = std::filesystem::path(*value);
				else if (argument == "--game")
					options.game = *value;
				else if (argument == "--platform")
					options.platform = *value;
				else if (argument == "--executable")
					options.executable = *value;
				else if (argument == "--memory-provider")
					options.memoryProvider = *value;
				else if (*value == "auto" || *value == "Auto")
				{
					options.autoEngineVersion = true;
				}
				else
				{
					options.engineVersion = ParseEngineVersion(*value);

					if (!options.engineVersion)
					{
						error = std::format("\"{}\" isn't \"auto\" or a supported engine version (4.0 to 6.0).", *value);
						return std::nullopt;
					}
				}
			}
			else if (argument == "--gobjects" || argument == "--gnames" || argument == "--gworld" || argument == "--gengine")
			{
				const auto rva = nextRva();
				if (!rva)
					return std::nullopt;

				if (argument == "--gobjects")
					options.gObjectsRva = rva;
				else if (argument == "--gnames")
					options.gNamesRva = rva;
				else if (argument == "--gworld")
					options.gWorldRva = rva;
				else
					options.gEngineRva = rva;
			}
			else
			{
				error = std::format("Unknown option {}.", argument);
				return std::nullopt;
			}
		}

		return options;
	}

	std::string Seconds(const std::chrono::steady_clock::time_point start)
	{
		const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;

		return std::format("{:.1f}s", elapsed.count());
	}

	bool WriteOutputs(const Outputs& outputs, const Reflection::Database& database, const EngineConfig& config, const std::unordered_map<uint32_t, std::string>& names, const std::filesystem::path& directory,
		const ExportOptions& exportOptions, const Language language, Engine* engine)
	{
		DumpProgress progress;

		const auto run = [&](const char* label, const std::filesystem::path& result, const auto& generate)
		{
			const auto start = std::chrono::steady_clock::now();

			if (!generate())
			{
				std::fprintf(stderr, "Writing the %s failed. Run with --verbose for details.\n", label);
				return false;
			}

			std::printf("Wrote the %s to %s (%s)\n", label, result.string().c_str(), Seconds(start).c_str());
			return true;
		};

		const auto check = [](const std::expected<void, std::string>& written)
		{
			if (!written)
				std::fprintf(stderr, "%s\n", written.error().c_str());

			return written.has_value();
		};

		if (outputs.sdk && !run("SDK", directory / Languages::FolderName("SDK", language), [&] { return check(LanguageGenerator::GenerateSdk(database, config, directory, language, exportOptions, progress)); }))
			return false;

		if (outputs.internalSdk && !run("internal SDK", directory / SdkGenerator::OutputFolderName(FeatureFlags::Sdk::ExperimentalInternal), [&]
		{
			const auto runtimeTarget = ExportTargets::InternalSdk(config, engine, ExecutableDirectory() / "Configs");

			if (!runtimeTarget)
			{
				std::fprintf(stderr, "%s\n", runtimeTarget.error().c_str());
				return false;
			}

			if (runtimeTarget->processEventIndex < 0)
				std::fprintf(stderr, "Warning: the ProcessEvent index is unknown, generated functions won't run. Set Engine.ProcessEventIndex in the config.\n");

			return SdkGenerator::Generate(database, config, directory, FeatureFlags::Sdk::ExperimentalInternal, *runtimeTarget, exportOptions, progress);
		}))
			return false;

		if (outputs.mdk && !run("MDK", directory / Languages::FolderName("MDK", language), [&]
		{
			const auto testTarget = ExportTargets::Mdk(config, engine ? &engine->GetProcess() : nullptr, ExecutableDirectory() / "Configs", language);

			if (!testTarget)
			{
				std::fprintf(stderr, "%s\n", testTarget.error().c_str());
				return false;
			}

			return check(LanguageGenerator::GenerateMdk(database, config, directory, language, *testTarget, exportOptions, progress));
		}))
			return false;

		if (outputs.dumpspace &&
			!run("Dumpspace files", directory, [&] { return DumpspaceGenerator::Generate(database, config, directory, DecryptionScript::ResolvePath(config.decryptionScript, ExecutableDirectory() / "Configs"), progress); }))
			return false;

		if (outputs.names && !run("FName dump", directory, [&] { return NameDump::Generate(names, directory, progress); }))
			return false;

		if (outputs.idaMappings && !run("IDA mappings", IdaMappingGenerator::OutputPath(directory), [&] { return IdaMappingGenerator::Generate(database, config, engine, directory, progress); }))
			return false;

		if (outputs.objects && engine && !run("GObjects dump", directory, [&] { return ObjectDump::Generate(*engine, directory, progress); }))
			return false;

		if (outputs.vtables && engine && !run("vtable dump", directory, [&] { return VTableDump::Generate(*engine, directory, progress); }))
			return false;

		return true;
	}

	std::optional<uint32_t> FindProcessId(const std::string& process)
	{
		if (const auto processId = ParseNumber(process))
			return static_cast<uint32_t>(*processId);

		if (const auto processId = Process::Find(process))
			return processId;

		return std::nullopt;
	}

	int ListProcesses(const Options& options)
	{
		auto processes = Process::List();

		std::ranges::sort(processes, {}, &RunningProcess::processId);

		std::printf("%8s  %8s  %7s  %s\n", "PID", "PID hex", "Threads", "Name");

		for (const auto& process : processes)
		{
			const bool matches = options.filter.empty() || TextHelpers::ContainsIgnoreCase(process.name, options.filter);

			if (!matches)
				continue;

			std::printf("%8u  %8X  %7d  %s\n", process.processId, process.processId, process.threadCount, process.name.c_str());
		}

		return exitSuccess;
	}

	std::optional<Process> AttachProcess(const Options& options, const char* command)
	{
		if (options.process.empty())
		{
			std::fprintf(stderr, "%s needs --process.\n", command);
			return std::nullopt;
		}

		const auto processId = FindProcessId(options.process);
		if (!processId)
		{
			std::fprintf(stderr, "No running process matches \"%s\".\n", options.process.c_str());
			return std::nullopt;
		}

		auto process = Process::Attach(*processId);
		if (!process)
		{
			std::fprintf(stderr, "Couldn't attach to PID %u: %s\n", *processId, Process::Describe(process.error()));
			return std::nullopt;
		}

		std::printf("Attached to %s (PID %u), main module at 0x%llX\n", process->Name().c_str(), process->Id(), static_cast<unsigned long long>(process->MainModule().baseAddress));

		return std::move(*process);
	}

	std::filesystem::path ConfigPathFor(const Options& options, const Process& process)
	{
		if (!options.configPath.empty())
			return options.configPath;

		return ExecutableDirectory() / "Configs" / (std::filesystem::path(process.Name()).stem().string() + ".toml");
	}

	std::optional<EngineConfig> PrepareConfig(const Options& options, const std::filesystem::path& configPath)
	{
		EngineConfig config = EngineConfig::Default(options.engineVersion.value_or(EngineVersion::UE4_27));

		std::error_code errorCode;

		if (std::filesystem::exists(configPath, errorCode))
		{
			auto loaded = EngineConfig::Load(configPath);
			if (!loaded)
			{
				std::fprintf(stderr, "%s\n", loaded.error().c_str());
				return std::nullopt;
			}

			config = std::move(*loaded);
			std::printf("Loaded %s\n", configPath.string().c_str());

			if (!config.nameMap.empty() && !config.nameMapEntries)
				std::fprintf(stderr, "Warning: the name map %s doesn't exist, so obfuscated names stay as they are.\n", config.nameMap.c_str());
		}

		if (options.engineVersion && config.version != *options.engineVersion)
		{
			const auto offsets = config.offsets;

			config = EngineConfig::Default(*options.engineVersion);
			config.offsets = offsets;
		}

		if (options.engineVersion)
			config.autoVersion = false;

		if (options.autoEngineVersion)
			config.autoVersion = true;

		if (options.gObjectsRva)
			config.SetOffsetRva("GObjects", *options.gObjectsRva);

		if (options.gNamesRva)
			config.SetOffsetRva("GNames", *options.gNamesRva);

		if (options.gWorldRva)
			config.SetOffsetRva("GWorld", *options.gWorldRva);

		if (options.gEngineRva)
			config.SetOffsetRva("GEngine", *options.gEngineRva);

		if (options.saveConfig)
		{
			std::filesystem::create_directories(configPath.parent_path(), errorCode);

			if (!config.Save(configPath))
			{
				std::fprintf(stderr, "Couldn't write %s\n", configPath.string().c_str());
				return std::nullopt;
			}

			std::printf("Saved %s\n", configPath.string().c_str());
		}

		return config;
	}

	bool WaitForFix(const Process& process, const DumpRepair::Problem& problem, EngineSetup& setup, const std::filesystem::path& configDirectory, const uint16_t port, bool& ignoreChecks)
	{
		bool shouldContinue = false;

		ScriptEngine scriptEngine([&process]() { return &process; });
		McpServer server;

		McpTools::Register(server, scriptEngine, [&process]() { return &process; }, [&]()
		{
			McpTools::SessionContext context;

			if (shouldContinue)
			{
				context.busy = true;
				context.status = "The dump is running.";
				return context;
			}

			context.config = &setup.config;
			context.configDirectory = configDirectory;
			context.problem = &problem;
			context.setup = &setup;
			context.applyFix = [&](const DumpRepair::Fix& fix) { return DumpRepair::Apply(process, setup, configDirectory, fix); };

			context.continueDump = [&](const bool ignoreProblem)
			{
				ignoreChecks = ignoreProblem;
				shouldContinue = true;
				return true;
			};

			return context;
		});

		if (!server.Start(port))
		{
			std::fprintf(stderr, "Couldn't listen on port %u. Another program may be using it.\n", port);
			return false;
		}

		std::printf("The dump is paused. Waiting for a fix through the MCP server on http://127.0.0.1:%u/mcp. Press Ctrl+C to stop.\n", port);
		std::fflush(stdout);

		while (!shouldContinue)
		{
			server.Poll();
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}

		std::printf("Continuing the dump.\n");
		std::fflush(stdout);

		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		server.Stop();

		return true;
	}

	std::unique_ptr<Engine> SetUpEngine(const Process& process, const EngineConfig& config, const std::filesystem::path& configPath, const bool saveFoundOffsets, const RepairOptions& repair = {})
	{
		const auto engineStart = std::chrono::steady_clock::now();
		const auto configDirectory = ExecutableDirectory() / "Configs";

		EngineSetup setup{ .config = config, .configPath = configPath };
		bool ignoreChecks = repair.ignoreChecks;

		auto result = DumpRepair::SetUp(process, setup, configDirectory, ignoreChecks);

		while (result.problem)
		{
			std::fprintf(stderr, "Setting up the engine failed.\n%s", DumpRepair::Describe(*result.problem).c_str());

			if (!repair.port)
			{
				std::error_code errorCode;

				if (result.problem->checks.empty() && !configPath.empty() && !std::filesystem::exists(configPath, errorCode))
					std::fprintf(stderr, "There's no engine config at %s. Pass --engine-version, and --gobjects and --gnames if they aren't found (--save-config keeps them).\n", configPath.string().c_str());

				if (result.problem->canContinueAnyway)
					std::fprintf(stderr, "Pass --ignore-checks to go on anyway, or --repair to fix it while the game stays attached.\n");

				return nullptr;
			}

			result.engine.reset();

			if (!WaitForFix(process, *result.problem, setup, configDirectory, *repair.port, ignoreChecks))
				return nullptr;

			result = DumpRepair::SetUp(process, setup, configDirectory, ignoreChecks);
		}

		auto* engine = &result.engine;

		const auto& foundOffsets = (*engine)->FoundOffsets();

		for (const auto& found : foundOffsets)
		{
			if (found.module.empty())
				std::printf("Found %s at RVA 0x%llX (%s)\n", found.name.c_str(), static_cast<unsigned long long>(found.rva), found.method.c_str());
			else
				std::printf("Found %s at %s+0x%llX (%s)\n", found.name.c_str(), found.module.c_str(), static_cast<unsigned long long>(found.rva), found.method.c_str());
		}

		const auto& setUpConfig = (*engine)->Config();

		if (saveFoundOffsets && setUpConfig.ToToml() != config.ToToml())
		{
			if (setUpConfig.Save(configPath))
				std::printf("Saved the detected layouts and offsets to %s\n", configPath.string().c_str());
			else
				std::fprintf(stderr, "Couldn't write %s\n", configPath.string().c_str());
		}

		const int processEventIndex = (*engine)->ProcessEventIndex();
		const auto processEventText = processEventIndex >= 0 ? std::format("0x{:X}", processEventIndex) : std::string("not found");

		const auto& engineConfig = (*engine)->Config();
		const auto engineText = engineConfig.versionFound || !engineConfig.autoVersion ? "Engine " + engineConfig.VersionName() + " set up" : std::string("Engine set up, version unknown");

		std::printf("%s (%s): %s ProcessEvent index: %s.\n", engineText.c_str(), Seconds(engineStart).c_str(), (*engine)->DetectionSummary().c_str(), processEventText.c_str());

		return std::move(*engine);
	}

	bool DumpPackages(Engine& engine, Reflection::Database& database)
	{
		DumpProgress progress;

		const auto dumpStart = std::chrono::steady_clock::now();

		if (!PackageGenerator::Generate(engine, database, progress))
		{
			std::fprintf(stderr, "Generating the packages failed. Run with --verbose for details.\n");
			return false;
		}

		std::printf("Dumped %zu packages from %d objects (%s)\n", database.Packages().size(), engine.Objects().Count(), Seconds(dumpStart).c_str());
		return true;
	}

	std::optional<std::string> ReadScript(const std::filesystem::path& scriptPath)
	{
		std::ifstream file(scriptPath, std::ios::binary);

		if (!file)
		{
			std::fprintf(stderr, "Couldn't read %s\n", scriptPath.string().c_str());
			return std::nullopt;
		}

		return std::string(std::istreambuf_iterator<char>(file), {});
	}

	int Dump(const Options& options)
	{
		auto process = AttachProcess(options, "dump");
		if (!process)
			return options.process.empty() ? exitUsage : exitFailure;

		const auto configPath = ConfigPathFor(options, *process);

		const auto config = PrepareConfig(options, configPath);
		if (!config)
			return exitFailure;

		const auto engine = SetUpEngine(*process, *config, configPath, options.saveConfig || options.repairPort, { options.repairPort, options.ignoreChecks });
		if (!engine)
			return exitFailure;

		Reflection::Database database;

		if (!DumpPackages(*engine, database))
			return exitFailure;

		if (!options.saveProject && !options.outputs.Any())
			return exitSuccess;

		const auto projectName = options.project.empty() ? std::filesystem::path(process->Name()).stem().string() : options.project;
		const auto projectDirectory = options.outputDirectory.empty() ? ExecutableDirectory() / "Projects" / projectName : options.outputDirectory;

		std::error_code errorCode;
		std::filesystem::create_directories(projectDirectory, errorCode);

		if (errorCode)
		{
			std::fprintf(stderr, "Couldn't create %s: %s\n", projectDirectory.string().c_str(), errorCode.message().c_str());
			return exitFailure;
		}

		const auto& engineConfig = engine->Config();
		const auto& names = engine->Names().CachedNames();

		if (options.saveProject)
		{
			const auto projectPath = projectDirectory / (projectName + ".uedproj");

			auto projectConfig = engineConfig;
			projectConfig.processEventIndex = engine->ProcessEventIndex();

			DumpProgress saveProgress;

			if (!ProjectFile::Save(projectPath, projectConfig, database, names, saveProgress))
			{
				std::fprintf(stderr, "Couldn't write %s\n", projectPath.string().c_str());
				return exitFailure;
			}

			std::printf("Saved %s\n", projectPath.string().c_str());
		}

		return WriteOutputs(options.outputs, database, engineConfig, names, projectDirectory, options.exportOptions, options.language, engine.get()) ? exitSuccess : exitFailure;
	}

	int SearchCode(const Options& options)
	{
		const bool searchesText = options.command == "strings";
		const auto& wanted = searchesText ? options.searchText : options.searchAddress;

		if (wanted.empty())
		{
			std::fprintf(stderr, "%s needs %s.\n", options.command.c_str(), searchesText ? "--text" : "--address");
			return exitUsage;
		}

		const auto process = AttachProcess(options, options.command.c_str());
		if (!process)
			return options.process.empty() ? exitUsage : exitFailure;

		const bool isRelative = wanted.starts_with('+');
		const auto number = searchesText ? std::optional<uint64_t>(0) : ParseNumber(isRelative ? std::string_view(wanted).substr(1) : std::string_view(wanted));

		if (!number)
		{
			std::fprintf(stderr, "\"%s\" isn't an address. Use a number like 0x14F0A20, or +0x14F0A20 from the main module.\n", wanted.c_str());
			return exitUsage;
		}

		const uint64_t address = isRelative ? process->MainModule().baseAddress + *number : *number;
		const CodeSearch search(*process);

		if (searchesText)
		{
			std::printf("%s", CodeReport::Strings(*process, search, wanted, options.searchLimit.value_or(50), true).c_str());
			return exitSuccess;
		}

		if (options.command == "references")
		{
			std::printf("%s", CodeReport::References(*process, search, address, options.searchLimit.value_or(100)).c_str());
			return exitSuccess;
		}

		const auto text = CodeReport::Disassembly(*process, search, address, options.searchLimit.value_or(0));

		if (!text)
		{
			std::fprintf(stderr, "%s\n", text.error().c_str());
			return exitFailure;
		}

		std::printf("%s", text->c_str());
		return exitSuccess;
	}

	int RunLua(const Options& options)
	{
		if (options.scriptPath.empty())
		{
			std::fprintf(stderr, "run-lua needs --script.\n");
			return exitUsage;
		}

		const auto code = ReadScript(options.scriptPath);
		if (!code)
			return exitFailure;

		auto process = AttachProcess(options, "run-lua");
		if (!process)
			return options.process.empty() ? exitUsage : exitFailure;

		Reflection::Database database;
		std::filesystem::path configPath;
		EngineConfig config;

		if (!options.project.empty())
		{
			auto loaded = ProjectFile::Load(options.project, database);
			if (!loaded)
			{
				std::fprintf(stderr, "%s\n", loaded.error().c_str());
				return exitFailure;
			}

			config = std::move(loaded->config);
			std::printf("Loaded %s: %zu packages\n", options.project.c_str(), database.Packages().size());
		}
		else
		{
			configPath = ConfigPathFor(options, *process);

			auto prepared = PrepareConfig(options, configPath);
			if (!prepared)
				return exitFailure;

			config = std::move(*prepared);
		}

		const auto engine = SetUpEngine(*process, config, configPath, options.saveConfig && options.project.empty());
		if (!engine)
			return exitFailure;

		if (options.project.empty() && !DumpPackages(*engine, database))
			return exitFailure;

		const Process& attachedProcess = *process;

		ScriptEngine scriptEngine([&attachedProcess]() -> const Process* { return &attachedProcess; }, [&engine, &database]() { return ScriptEngine::GameContext{ engine.get(), &database, 1 }; });
		scriptEngine.SetTimeLimit(std::chrono::hours(24));

		const auto result = scriptEngine.Run(*code, options.scriptPath.filename().string());

		std::printf("%s", result.output.c_str());

		if (!result.returnValue.empty())
			std::printf("Returned: %s\n", result.returnValue.c_str());

		if (!result.succeeded)
		{
			std::fprintf(stderr, "%s\n", result.error.c_str());
			return exitFailure;
		}

		return exitSuccess;
	}

	int MapNames(const Options& options)
	{
		if (options.referencePath.empty())
		{
			std::fprintf(stderr, "map-names needs --reference.\n");
			return exitUsage;
		}

		auto process = AttachProcess(options, "map-names");
		if (!process)
			return options.process.empty() ? exitUsage : exitFailure;

		const auto configPath = ConfigPathFor(options, *process);

		auto prepareOptions = options;
		prepareOptions.saveConfig = false;

		auto config = PrepareConfig(prepareOptions, configPath);
		if (!config)
			return exitFailure;

		const auto engine = SetUpEngine(*process, *config, configPath, false);
		if (!engine)
			return exitFailure;

		Reflection::Database database;

		if (!DumpPackages(*engine, database))
			return exitFailure;

		const auto matchStart = std::chrono::steady_clock::now();
		const auto knownNames = config->nameMapEntries ? *config->nameMapEntries : NameMap{};

		const auto result = NameMatching::Match(database, options.referencePath, engine->Names().CachedNames(), knownNames);
		if (!result)
		{
			std::fprintf(stderr, "%s\n", result.error().c_str());
			return exitFailure;
		}

		const auto configDirectory = configPath.parent_path();
		const auto mapPath = options.outputDirectory.empty() ? configDirectory / "Names" / (std::filesystem::path(process->Name()).stem().string() + ".toml") : options.outputDirectory;

		std::error_code errorCode;
		std::filesystem::create_directories(mapPath.parent_path(), errorCode);

		if (!NameMapFile::Save(mapPath, result->names))
		{
			std::fprintf(stderr, "Couldn't write %s\n", mapPath.string().c_str());
			return exitFailure;
		}

		std::printf("Matched %d types with the reference: %zu names mapped, %d of them new (%s)\n", result->matchedTypes, result->names.size(), result->newNames, Seconds(matchStart).c_str());
		std::printf("Wrote %s\n", mapPath.string().c_str());

		const auto relativePath = std::filesystem::relative(mapPath, configDirectory, errorCode);
		const bool insideConfigs = !errorCode && !relativePath.empty() && *relativePath.begin() != "..";
		const auto mapSetting = insideConfigs ? relativePath.generic_string() : std::filesystem::absolute(mapPath).generic_string();

		if (!options.saveConfig)
		{
			std::printf("Set Map = '%s' under [Names] in %s, or run with --save-config, to use it\n", mapSetting.c_str(), configPath.string().c_str());
			return exitSuccess;
		}

		config->nameMap = mapSetting;

		if (!config->Save(configPath))
		{
			std::fprintf(stderr, "Couldn't write %s\n", configPath.string().c_str());
			return exitFailure;
		}

		std::printf("Saved %s\n", configPath.string().c_str());
		return exitSuccess;
	}

	int FindOffsets(const Options& options)
	{
		const auto process = AttachProcess(options, "find-offsets");
		if (!process)
			return exitFailure;

		const auto configPath = ConfigPathFor(options, *process);

		auto prepareOptions = options;
		prepareOptions.saveConfig = false;

		auto config = PrepareConfig(prepareOptions, configPath);
		if (!config)
			return exitFailure;

		auto decryption = DecryptionScript::Load(*config, ExecutableDirectory() / "Configs", [&process]() { return &*process; });
		if (!decryption)
		{
			std::fprintf(stderr, "%s\n", decryption.error().c_str());
			return exitFailure;
		}

		const auto searchStart = std::chrono::steady_clock::now();

		const auto search = OffsetFinder::FindAll(*process, *config, *decryption);

		for (const auto& found : search.found)
		{
			const auto* configured = config->FindOffset(found.name);
			const std::string configuredModule = configured ? configured->module : std::string();
			const uint64_t configuredRva = Engine::ResolveRva(*config, &*process, found.name);
			const bool matches = configuredRva == found.rva && TextHelpers::EqualsIgnoreCase(configuredModule, found.module);

			const std::string comparison = matches ? "matches the config" : configuredRva ? std::format("the config has {}", TextHelpers::OffsetText(configuredModule, configuredRva)) : "not in the config";

			std::printf("%-25s %-12s %s; %s\n", found.name.c_str(), TextHelpers::OffsetText(found.module, found.rva).c_str(), found.method.c_str(), comparison.c_str());
		}

		for (const auto& failure : search.failures)
			std::printf("%s\n", failure.c_str());

		for (const auto& [memberPath, value] : search.memberOffsets)
		{
			const auto pinned = config->memberOffsetOverrides.find(memberPath);
			const std::string comparison = pinned == config->memberOffsetOverrides.end() ? "not pinned in the config" : pinned->second == value ? "matches the config" : std::format("the config has 0x{:X}", pinned->second);

			std::printf("%-45s 0x%-8X %s\n", memberPath.c_str(), value, comparison.c_str());
		}

		if (!search.notFoundMembers.empty())
		{
			std::string notFound;

			for (const auto& memberPath : search.notFoundMembers)
				notFound += (notFound.empty() ? "" : ", ") + memberPath;

			std::printf("Members not found: %s\n", notFound.c_str());
		}

		std::printf("Searched in %s\n", Seconds(searchStart).c_str());

		const bool foundMembers = config->autoVersion && !search.memberOffsets.empty();

		if (options.saveConfig && (!search.found.empty() || foundMembers))
		{
			for (const auto& found : search.found)
				OffsetFinder::Apply(*config, found);

			if (foundMembers)
			{
				for (const auto& [memberPath, value] : search.memberOffsets)
					config->memberOffsetOverrides.erase(memberPath);

				config->measuredMemberOffsets = search.changedMemberOffsets;
			}

			std::error_code errorCode;
			std::filesystem::create_directories(configPath.parent_path(), errorCode);

			if (!config->Save(configPath))
			{
				std::fprintf(stderr, "Couldn't write %s\n", configPath.string().c_str());
				return exitFailure;
			}

			std::printf("Saved %s\n", configPath.string().c_str());
		}

		return search.failures.empty() ? exitSuccess : exitFailure;
	}

	int DownloadConfig(const Options& options)
	{
		const auto entries = DumpspaceConfigs::List();
		if (!entries)
		{
			std::fprintf(stderr, "%s\n", entries.error().c_str());
			return exitFailure;
		}

		if (options.game.empty())
		{
			std::printf("%-40s  %-9s  %-16s  %s\n", "Game", "Platform", "Uploader", "Decryption script");

			for (const auto& entry : *entries)
			{
				const bool matches = options.filter.empty() || TextHelpers::ContainsIgnoreCase(entry.gameName, options.filter);

				if (matches)
					std::printf("%-40s  %-9s  %-16s  %s\n", entry.gameName.c_str(), entry.platform.c_str(), entry.uploader.c_str(), entry.hasDecryption ? "yes" : "no");
			}

			return exitSuccess;
		}

		std::string executableStem;

		if (!options.executable.empty())
			executableStem = std::filesystem::path(options.executable).stem().string();
		else if (!options.process.empty())
		{
			const auto process = AttachProcess(options, "download-config");
			if (!process)
				return exitFailure;

			executableStem = std::filesystem::path(process->Name()).stem().string();
		}
		else
		{
			std::fprintf(stderr, "download-config needs --process or --executable to name the config.\n");
			return exitUsage;
		}

		const auto entry = DumpspaceConfigs::Find(*entries, options.game, options.platform);
		if (!entry)
		{
			std::fprintf(stderr, "%s\n", entry.error().c_str());
			return exitFailure;
		}

		const auto files = DumpspaceConfigs::Download(*entry);
		if (!files)
		{
			std::fprintf(stderr, "%s\n", files.error().c_str());
			return exitFailure;
		}

		const auto installed = DumpspaceConfigs::Install(*files, ExecutableDirectory() / "Configs", executableStem);
		if (!installed)
		{
			std::fprintf(stderr, "%s\n", installed.error().c_str());
			return exitFailure;
		}

		std::printf("Saved the Dumpspace config of %s (%s) as %s%s\n", entry->gameName.c_str(), entry->platform.c_str(), installed->string().c_str(), files->decryption.empty() ? "" : ", with its decryption script");

		return exitSuccess;
	}

	int ExportLua(const Options& options)
	{
		if (options.project.empty() || options.scriptPath.empty())
		{
			std::fprintf(stderr, "export-lua needs --project with a .uedproj file and --script.\n");
			return exitUsage;
		}

		if (options.outputs.sdk || options.outputs.dumpspace || options.outputs.names || options.outputs.objects || options.outputs.idaMappings || options.outputs.vtables)
		{
			std::fprintf(stderr, "export-lua only takes --mdk and --internal-sdk.\n");
			return exitUsage;
		}

		const auto code = ReadScript(options.scriptPath);
		if (!code)
			return exitFailure;

		const std::filesystem::path projectPath(options.project);

		Reflection::Database database;

		auto loaded = ProjectFile::Load(projectPath, database);
		if (!loaded)
		{
			std::fprintf(stderr, "%s\n", loaded.error().c_str());
			return exitFailure;
		}

		const bool exportAll = !options.outputs.mdk && !options.outputs.internalSdk;
		const auto gWorldRva = Engine::ResolveRva(loaded->config, nullptr, "GWorld");
		const auto* gWorldOffset = loaded->config.FindOffset("GWorld");

		if (!gWorldRva)
			std::fprintf(stderr, "Warning: the project has no GWorld RVA, so GetWorld() won't work in the exported code.\n");

		const CppExporter::WriteRequest request{
			.scriptName = CppExporter::ScriptName(options.scriptPath),
			.gWorldRva = gWorldRva,
			.gWorldModule = gWorldOffset ? gWorldOffset->module : std::string(),
			.mdk = exportAll || options.outputs.mdk,
			.sdk = exportAll || options.outputs.internalSdk,
		};

		const auto outputDirectory = options.outputDirectory.empty() ? projectPath.parent_path() : options.outputDirectory;

		const auto written = CppExporter::Write(*code, database, outputDirectory, request);
		if (!written)
		{
			std::fprintf(stderr, "%s", written.error().c_str());
			return exitFailure;
		}

		for (const auto& path : *written)
			std::printf("Wrote %s\n", path.string().c_str());

		return exitSuccess;
	}

	int Generate(const Options& options)
	{
		if (options.project.empty())
		{
			std::fprintf(stderr, "generate needs --project with a .uedproj file.\n");
			return exitUsage;
		}

		if (!options.outputs.Any())
		{
			std::fprintf(stderr, "Nothing to write. Pass --sdk, --internal-sdk, --mdk, --dumpspace, --names, --idmap or --all.\n");
			return exitUsage;
		}

		if ((options.outputs.objects || options.outputs.vtables) && !options.allOutputs)
		{
			std::fprintf(stderr, "The GObjects and vtable dumps need the running game. Use dump instead.\n");
			return exitUsage;
		}

		const std::filesystem::path projectPath(options.project);

		Reflection::Database database;

		const auto loadStart = std::chrono::steady_clock::now();

		auto loaded = ProjectFile::Load(projectPath, database);
		if (!loaded)
		{
			std::fprintf(stderr, "%s\n", loaded.error().c_str());
			return exitFailure;
		}

		std::printf("Loaded %s: %zu packages, engine %s (%s)\n", projectPath.string().c_str(), database.Packages().size(), loaded->config.VersionName().c_str(), Seconds(loadStart).c_str());

		const auto outputDirectory = options.outputDirectory.empty() ? projectPath.parent_path() : options.outputDirectory;

		auto outputs = options.outputs;
		outputs.objects = false;
		outputs.vtables = false;

		return WriteOutputs(outputs, database, loaded->config, loaded->names, outputDirectory, options.exportOptions, options.language, nullptr) ? exitSuccess : exitFailure;
	}
}

int main(const int argumentCount, char** argumentValues)
{
	const std::vector<std::string_view> arguments(argumentValues + 1, argumentValues + argumentCount);

	if (arguments.empty() || arguments.front() == "-h" || arguments.front() == "--help" || std::ranges::contains(arguments, "--help"))
	{
		std::printf("%s", usageText);
		return arguments.empty() ? exitUsage : exitSuccess;
	}

	if (arguments.front() == "--version")
	{
		std::printf("UEDumper %s\n", UEDUMPER_VERSION);
		return exitSuccess;
	}

	std::string error;

	const auto options = ParseArguments(arguments, error);
	if (!options)
	{
		std::fprintf(stderr, "%s\n\n%s", error.c_str(), usageText);
		return exitUsage;
	}

	Logger::SetConsoleLevel(options->verbose ? LogLevel::All : LogLevel::Error);

	if (!MemoryProvider::Configure(options->memoryProvider))
	{
		std::fprintf(stderr, "\"%s\" isn't a memory provider address, use host:port such as 127.0.0.1:7878.\n", options->memoryProvider.c_str());
		return exitUsage;
	}

	if (options->command == "processes")
		return ListProcesses(*options);

	if (options->command == "dump")
		return Dump(*options);

	if (options->command == "strings" || options->command == "disassemble" || options->command == "references")
		return SearchCode(*options);

	if (options->command == "generate")
		return Generate(*options);

	if (options->command == "run-lua")
		return RunLua(*options);

	if (options->command == "export-lua")
		return ExportLua(*options);

	if (options->command == "download-config")
		return DownloadConfig(*options);

	if (options->command == "find-offsets")
		return FindOffsets(*options);

	if (options->command == "map-names")
		return MapNames(*options);

	std::fprintf(stderr, "Unknown command \"%s\".\n\n%s", options->command.c_str(), usageText);
	return exitUsage;
}
