#include "Apps/Desktop/Automation.hpp"

#include "Apps/Desktop/Platform/Window.hpp"
#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/Settings.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/Windows/DumpWindow.hpp"
#include "Apps/Desktop/Windows/ScriptWindow.hpp"
#include "Mcp/McpServer.hpp"
#include "Core/Base/Logger.hpp"
#include "Mcp/McpTools.hpp"
#include "Script/DecryptionScript.hpp"
#include "Script/Export/CppExporter.hpp"
#include "Script/LuaCompletion.hpp"
#include "Script/Repair/DumpRepair.hpp"
#include "Script/ScriptEngine.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace
{
	constexpr int minimumPort = 1024;
	constexpr int maximumPort = 65535;

	struct SessionCopy
	{
		EngineConfig config;
		std::optional<DumpRepair::Problem> problem;
		EngineSetup setup;
	};

	struct ToolCallState
	{
		uint64_t callNumber = 0;
		std::optional<const Process*> process;
		std::optional<ScriptEngine::GameContext> game;
		std::list<SessionCopy> sessions;
	};

	std::unique_ptr<ScriptEngine> scriptEngine;
	std::unique_ptr<McpServer> mcpServer;
	Rml::String mcpError;

	using Clock = std::chrono::steady_clock;

	constexpr auto toolDisplayTime = std::chrono::milliseconds(1500);

	Rml::String shownTool;
	Clock::time_point lastToolActivity;

	ToolCallState toolCall;

	std::unique_ptr<Engine> toolEngine;
	const Engine* copiedEngine = nullptr;
	uint64_t copiedGeneration = 0;

	Engine* ToolEngine()
	{
		const auto* sessionEngine = Session::GetEngine();
		const auto generation = Session::DumpGeneration();

		if (sessionEngine != copiedEngine || generation != copiedGeneration)
		{
			toolEngine = sessionEngine ? sessionEngine->Copy() : nullptr;
			copiedEngine = sessionEngine;
			copiedGeneration = generation;
		}

		return toolEngine.get();
	}

	ToolCallState& CurrentToolCall()
	{
		const auto callNumber = mcpServer->StartedCalls();

		if (toolCall.callNumber != callNumber)
			toolCall = { .callNumber = callNumber };

		return toolCall;
	}

	const Process* AttachedProcess()
	{
		auto& process = CurrentToolCall().process;

		if (!process)
			mcpServer->RunWhenPolled([&process] { process = State::process ? &*State::process : nullptr; });

		return *process;
	}

	ScriptEngine::GameContext CurrentGame()
	{
		auto& game = CurrentToolCall().game;
		if (game)
			return *game;

		mcpServer->RunWhenPolled([&game]
		{
			const bool hasGame = !Session::IsBusy() && Session::HasDump() && Session::GetEngine();

			game = hasGame ? ScriptEngine::GameContext{ ToolEngine(), &Session::Database(), Session::DumpGeneration() } : ScriptEngine::GameContext{};
		});

		return *game;
	}

	std::expected<std::string, std::string> ApplyFix(const DumpRepair::Fix& fix)
	{
		std::expected<std::string, std::string> applied;
		mcpServer->RunWhenPolled([&] { applied = Session::ApplyFix(fix); });

		return applied;
	}

	bool ContinueDump(const bool ignoreProblem)
	{
		bool isContinued = false;
		mcpServer->RunWhenPolled([&] { isContinued = DumpWindow::Continue(ignoreProblem); });

		return isContinued;
	}

	void ReloadConfig()
	{
		mcpServer->RunWhenPolled([]
		{
			if (!State::process)
				return;

			Session::LoadConfigFor(*State::process);
			State::Model().DirtyAllVariables();
		});
	}

	McpTools::SessionContext ReadSession(std::list<SessionCopy>& sessions)
	{
		if (Session::IsBusy())
		{
			const auto& progress = Session::Progress();
			const auto steps = progress.Steps();
			const auto activity = steps.empty() ? std::string() : " " + steps.back().text + ".";

			return {
				.busy = true,
				.status = std::format("Working: step {} of 4, {} of {}.{}", progress.phase.load() + 1, progress.done.load(), progress.total.load(), activity),
				.allowsConfigDownloads = Settings::dumpspaceDownloads,
			};
		}

		auto& session = sessions.emplace_back();

		McpTools::SessionContext context;
		context.engine = ToolEngine();

		session.config = context.engine ? context.engine->Config() : Session::Config();

		context.config = &session.config;
		context.configDirectory = Session::ConfigDirectory();
		context.allowsConfigDownloads = Settings::dumpspaceDownloads;
		context.reloadConfig = &ReloadConfig;

		if (const auto* problem = Session::DumpProblem())
		{
			session.problem = *problem;
			session.setup = Session::DumpSetup();

			context.problem = &*session.problem;
			context.setup = &session.setup;
			context.applyFix = &ApplyFix;
			context.continueDump = &ContinueDump;
		}

		if (!Session::HasDump())
			return context;

		context.database = &Session::Database();
		context.names = context.engine ? &context.engine->Names().CachedNames() : &Session::Names();
		context.projectDirectory = Session::ProjectDirectory();
		context.exportOptions = Settings::exportOptions;

		return context;
	}

	McpTools::SessionContext CurrentSession()
	{
		auto& sessions = CurrentToolCall().sessions;

		McpTools::SessionContext context;
		mcpServer->RunWhenPolled([&] { context = ReadSession(sessions); });

		return context;
	}

	Rml::String McpAddress()
	{
		return std::format("http://127.0.0.1:{}/mcp", mcpServer ? mcpServer->Port() : 0);
	}

	void ApplyMcpSetting()
	{
		mcpError.clear();

		if (!Settings::mcpEnabled)
		{
			mcpServer->Stop();
			return;
		}

		if (Settings::mcpPort < minimumPort || Settings::mcpPort > maximumPort)
		{
			mcpServer->Stop();
			mcpError = std::format("The port has to be between {} and {}.", minimumPort, maximumPort);
			return;
		}

		const auto port = static_cast<uint16_t>(Settings::mcpPort);

		if (mcpServer->IsRunning() && mcpServer->Port() == port)
			return;

		if (!mcpServer->Start(port))
			mcpError = std::format("Couldn't listen on port {}. Another program may be using it.", port);
	}

	void DirtyMcpStatus()
	{
		State::Dirty("mcp_running");
		State::Dirty("mcp_status");
		State::Dirty("mcp_error");
	}

	void UpdateShownTool()
	{
		const auto now = Clock::now();
		auto runningTool = mcpServer ? mcpServer->RunningTool() : std::string();

		if (!runningTool.empty())
			lastToolActivity = now;
		else if (now - lastToolActivity < toolDisplayTime)
			return;

		if (runningTool == shownTool)
			return;

		shownTool = std::move(runningTool);
		State::Dirty("mcp_tool");
	}

	std::unique_ptr<ScriptEngine> CreateScriptEngine()
	{
		const Process* process = State::process ? &*State::process : nullptr;
		const bool hasGame = !Session::IsBusy() && Session::HasDump() && Session::GetEngine();

		const std::shared_ptr<Engine> engine = hasGame ? Session::GetEngine()->Copy() : nullptr;
		const auto game = hasGame ? ScriptEngine::GameContext{ engine.get(), &Session::Database(), Session::DumpGeneration() } : ScriptEngine::GameContext{};

		return std::make_unique<ScriptEngine>([process] { return process; }, [engine, game] { return game; });
	}

	std::expected<std::string, std::string> ExportScript(const std::string& source, const std::string& name)
	{
		const auto& config = Session::Config();
		const auto gWorldRva = Engine::ResolveRva(config, State::process ? &*State::process : nullptr, "GWorld");
		const auto* gWorldOffset = config.FindOffset("GWorld");

		const auto written = CppExporter::Write(source, Session::Database(), Session::ProjectDirectory(), { CppExporter::ScriptName(name), gWorldRva, gWorldOffset ? gWorldOffset->module : std::string(), true, true });

		if (!written)
			return std::unexpected(written.error());

		std::string text = "Wrote:\n";

		for (const auto& path : *written)
			text += State::DisplayPath(path) + "\n";

		return text;
	}

	std::filesystem::path UsedDecryption()
	{
		const auto& script = Session::Config().decryptionScript;

		return script.empty() ? std::filesystem::path() : DecryptionScript::ResolvePath(script, Session::ConfigDirectory()).lexically_normal();
	}

	std::string ConfigPathText(const std::filesystem::path& path)
	{
		const auto relativePath = path.lexically_normal().lexically_relative(Session::ConfigDirectory().lexically_normal());

		return (relativePath.empty() ? path : relativePath).generic_string();
	}

	bool UseDecryption(const std::filesystem::path& path)
	{
		if (!State::process || Automation::RefuseWhileToolRuns())
			return false;

		if (Session::IsBusy())
		{
			State::ShowToast("Wait for the running task to finish");
			return false;
		}

		auto& config = Session::Config();

		config.decryptionScript = ConfigPathText(path);
		config.detectionDone = false;

		if (!Session::SaveConfig())
		{
			State::ShowToast("Couldn't save the engine config");
			return false;
		}

		State::Model().DirtyAllVariables();
		return true;
	}

	ScriptWindow::Suggestions Suggest(const std::string& source, const size_t cursor, const bool isDecryption)
	{
		const bool hasTypes = Session::HasDump() && !Session::IsBusy();
		auto found = LuaCompletion::Find(source, cursor, hasTypes ? &Session::Database() : nullptr, isDecryption);

		ScriptWindow::Suggestions suggestions{ .start = found.start, .canUseLibrary = found.canUseLibrary };
		suggestions.entries.reserve(found.entries.size());

		for (auto& entry : found.entries)
			suggestions.entries.push_back({ std::move(entry.name), std::move(entry.detail), std::move(entry.origin), std::move(entry.arguments) });

		return suggestions;
	}

	ScriptWindow::Task TestDecryption(const std::filesystem::path& path)
	{
		EngineSetup setup{ .config = Session::Config(), .configPath = Session::ConfigPath() };
		setup.config.decryptionScript = ConfigPathText(path);

		const auto progress = std::make_shared<DumpProgress>();

		const auto run = [process = &*State::process, setup, progress, configDirectory = Session::ConfigDirectory()]() mutable -> ScriptResult
		{
			const DumpProgress::Scope scope(*progress);

			const int firstLogEntry = Logger::GetEntryCount();
			const auto result = DumpRepair::SetUp(*process, setup, configDirectory, false, progress.get());
			const auto warnings = DumpRepair::ScriptWarningsSince(firstLogEntry);

			if (progress->IsCancelled())
				return { .stopped = true };

			if (result.problem)
				return { .error = "This script isn't enough yet. Nothing was changed.\n\n" + DumpRepair::Describe(*result.problem) + warnings };

			return { .succeeded = true, .output = "The setup works with this script, and every required check passes.\n\n" + EngineChecks::Describe(EngineChecks::Run(*result.engine)) + warnings };
		};

		const auto activity = [progress]
		{
			const auto steps = progress->Steps();

			return steps.empty() ? std::string("Testing") : steps.back().text;
		};

		return { .run = run, .stop = [progress] { progress->cancelRequested = true; }, .activity = activity };
	}
}

void Automation::Bind(Rml::DataModelConstructor& constructor)
{
	constructor.Bind("mcp_enabled", &Settings::mcpEnabled);
	constructor.Bind("mcp_port", &Settings::mcpPort);
	constructor.Bind("mcp_error", &mcpError);
	constructor.Bind("mcp_tool", &shownTool);

	constructor.BindFunc("mcp_running", [](Rml::Variant& value) { value = mcpServer && mcpServer->IsRunning(); });

	constructor.BindFunc("mcp_status", [](Rml::Variant& value)
	{
		if (!mcpError.empty())
			value = mcpError;
		else if (mcpServer && mcpServer->IsRunning())
			value = "Listening on " + McpAddress();
		else
			value = Rml::String("Off");
	});

	constructor.BindEventCallback("copy_mcp_address", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { State::CopyText(McpAddress(), "Copied the MCP address"); });
}

void Automation::Initialize()
{
	ScriptWindow::SetHandlers({
		.createEngine = &CreateScriptEngine,
		.hasDump = &Session::HasDump,
		.exportScript = &ExportScript,
		.decryptionFolder = (Session::ConfigDirectory() / "Decryption").lexically_normal(),
		.usedDecryption = &UsedDecryption,
		.useDecryption = &UseDecryption,
		.testDecryption = &TestDecryption,
		.suggest = &Suggest,
	});

	scriptEngine = std::make_unique<ScriptEngine>(&AttachedProcess, &CurrentGame);
	mcpServer = std::make_unique<McpServer>();

	mcpServer->SetWakeCallback(&Window::Wake);
	McpTools::Register(*mcpServer, *scriptEngine, &AttachedProcess, &CurrentSession);
	mcpServer->RunToolsInBackground();

	ApplyMcpSetting();
	DirtyMcpStatus();
}

void Automation::Update(Rml::DataModelHandle model)
{
	if (mcpServer)
		mcpServer->Poll();

	UpdateShownTool();

	if (model.IsVariableDirty("mcp_enabled") || model.IsVariableDirty("mcp_port"))
	{
		ApplyMcpSetting();
		DirtyMcpStatus();
	}
}

void Automation::Shutdown()
{
	ScriptWindow::Shutdown();

	if (mcpServer)
		mcpServer->Close();

	mcpServer.reset();
	scriptEngine.reset();
	toolEngine.reset();
}

std::string Automation::ServerAddress()
{
	return std::format("http://127.0.0.1:{}/mcp", Settings::mcpPort);
}

bool Automation::EnableServer()
{
	if (Settings::mcpEnabled)
		return false;

	Settings::mcpEnabled = true;
	Settings::Save();

	State::Model().DirtyVariable("mcp_enabled");

	return true;
}

bool Automation::IsToolRunning()
{
	return mcpServer && !mcpServer->RunningTool().empty();
}

bool Automation::RefuseWhileToolRuns()
{
	if (ScriptWindow::IsRunning())
	{
		State::ShowToast("Stop the running script first");
		return true;
	}

	const auto runningTool = mcpServer ? mcpServer->RunningTool() : std::string();
	if (runningTool.empty())
		return false;

	State::ShowToast("Wait until the AI agent's " + runningTool + " finishes");
	return true;
}
