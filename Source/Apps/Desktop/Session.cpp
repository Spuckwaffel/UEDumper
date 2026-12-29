#include "Apps/Desktop/Session.hpp"

#include "Apps/Desktop/Platform/Window.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/Workspace.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Detection/OffsetFinder.hpp"
#include "Core/Dump/PackageGenerator.hpp"
#include "Core/Project/ProjectFile.hpp"

#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace
{
	EngineConfig config;
	std::filesystem::path configPath;
	Session::ConfigSource configSource = Session::ConfigSource::None;
	std::filesystem::path projectDirectory;

	std::unique_ptr<Engine> engine;
	Reflection::Database database;
	std::unordered_map<uint32_t, std::string> loadedNames;
	bool hasDump = false;
	uint64_t dumpGeneration = 0;

	DumpProgress progress;
	std::jthread worker;
	std::mutex resultMutex;
	bool jobRunning = false;
	bool jobFinished = false;
	bool jobSucceeded = false;
	std::string jobError;
	Session::JobDone jobDone;

	EngineSetup dumpSetup;
	std::optional<DumpRepair::Problem> dumpProblem;

	std::string ExecutableStem(const Process& process)
	{
		auto name = std::filesystem::path(process.Name()).stem().string();

		return name.empty() ? std::string("Game") : name;
	}
}

std::filesystem::path Session::ConfigDirectory()
{
	return Window::GetBaseDirectory() / "Configs";
}

std::filesystem::path Session::ConfigPathFor(const Process& process)
{
	return ConfigDirectory() / (ExecutableStem(process) + ".toml");
}

Session::ConfigSource Session::LoadConfigFor(const Process& process)
{
	configPath = ConfigPathFor(process);

	std::error_code errorCode;

	if (!std::filesystem::exists(configPath, errorCode))
	{
		config = EngineConfig::Default(EngineVersion::UE4_27);
		configSource = ConfigSource::Created;

		Logger::Log(LogLevel::Info, "CONFIG", "No engine config for %s yet, starting from the 4.27 defaults", ExecutableStem(process).c_str());
		return configSource;
	}

	auto loaded = EngineConfig::Load(configPath);

	if (!loaded)
	{
		config = EngineConfig::Default(EngineVersion::UE4_27);
		configSource = ConfigSource::Unreadable;

		Logger::Log(LogLevel::Error, "CONFIG", "%s", loaded.error().c_str());
		return configSource;
	}

	config = std::move(*loaded);
	configSource = ConfigSource::Loaded;

	Logger::Log(LogLevel::Info, "CONFIG", "Loaded %s", configPath.string().c_str());
	return configSource;
}

void Session::DetachProcess()
{
	engine.reset();

	BeginDump();

	config = EngineConfig();
	configPath.clear();
	configSource = ConfigSource::None;

	State::process.reset();
}

Session::ConfigSource Session::GetConfigSource()
{
	return configSource;
}

const std::filesystem::path& Session::ConfigPath()
{
	return configPath;
}

EngineConfig& Session::Config()
{
	return config;
}

bool Session::SaveConfig()
{
	if (configPath.empty())
		return false;

	std::error_code errorCode;
	std::filesystem::create_directories(configPath.parent_path(), errorCode);

	if (!config.Save(configPath))
	{
		Logger::Log(LogLevel::Error, "CONFIG", "Couldn't write %s", configPath.string().c_str());
		return false;
	}

	configSource = ConfigSource::Loaded;

	Logger::Log(LogLevel::Info, "CONFIG", "Saved %s", configPath.string().c_str());
	return true;
}

bool Session::IsConfigReady()
{
	return configSource == ConfigSource::Loaded;
}

bool Session::CanDump()
{
	return State::process && (configSource == ConfigSource::Loaded || configSource == ConfigSource::Created);
}

std::filesystem::path Session::ProjectsDirectory()
{
	return Window::GetBaseDirectory() / "Projects";
}

std::filesystem::path Session::ProjectDirectory()
{
	return projectDirectory;
}

void Session::SetProjectDirectory(const std::filesystem::path& directory)
{
	projectDirectory = directory;
}

Engine* Session::GetEngine()
{
	return engine.get();
}

Reflection::Database& Session::Database()
{
	return database;
}

const std::unordered_map<uint32_t, std::string>& Session::Names()
{
	return engine ? engine->Names().CachedNames() : loadedNames;
}

bool Session::HasDump()
{
	return hasDump;
}

uint64_t Session::DumpGeneration()
{
	return dumpGeneration;
}

void Session::RunJob(JobWork work, JobDone done)
{
	if (jobRunning)
		return;

	if (worker.joinable())
		worker.join();

	progress.Reset();

	jobRunning = true;
	jobFinished = false;
	jobDone = std::move(done);

	worker = std::jthread([work = std::move(work)]
	{
		const DumpProgress::Scope scope(progress);

		std::string error;
		const bool succeeded = work(progress, error);

		{
			const std::scoped_lock lock(resultMutex);
			jobSucceeded = succeeded;
			jobError = std::move(error);
			jobFinished = true;
		}

		Window::Wake();
	});
}

bool Session::IsBusy()
{
	return jobRunning;
}

const DumpProgress& Session::Progress()
{
	return progress;
}

void Session::CancelJob()
{
	progress.cancelRequested = true;
}

void Session::Update()
{
	if (!jobRunning)
		return;

	bool succeeded = false;
	std::string error;

	{
		const std::scoped_lock lock(resultMutex);

		if (!jobFinished)
			return;

		succeeded = jobSucceeded;
		error = std::move(jobError);
	}

	worker.join();
	jobRunning = false;

	auto done = std::move(jobDone);
	jobDone = {};

	if (done)
		done(succeeded, error);
}

void Session::BeginDump()
{
	dumpSetup = {};
	dumpProblem.reset();
}

const DumpRepair::Problem* Session::DumpProblem()
{
	return dumpProblem ? &*dumpProblem : nullptr;
}

const EngineSetup& Session::DumpSetup()
{
	return dumpSetup;
}

std::expected<std::string, std::string> Session::ApplyFix(const DumpRepair::Fix& fix)
{
	if (!State::process)
		return std::unexpected("No process is attached.");

	dumpSetup.config = config;
	dumpSetup.configPath = configPath;

	auto applied = DumpRepair::Apply(*State::process, dumpSetup, ConfigDirectory(), fix);

	config = dumpSetup.config;

	return applied;
}

bool Session::CreateEngine(DumpProgress& jobProgress, std::string& error, const bool ignoreProblem)
{
	jobProgress.BeginPhase(0, 0);

	if (!State::process)
	{
		error = "No process is attached.";
		return false;
	}

	engine.reset();
	database.Clear();
	loadedNames.clear();
	hasDump = false;
	dumpGeneration++;

	const bool needsSaving = configSource != ConfigSource::Loaded || dumpProblem.has_value();
	const auto previousConfig = config.ToToml();

	dumpSetup.config = config;
	dumpSetup.configPath = configPath;
	dumpProblem.reset();

	auto result = DumpRepair::SetUp(*State::process, dumpSetup, ConfigDirectory(), ignoreProblem, &jobProgress);

	if (jobProgress.IsCancelled())
	{
		error = "The dump was cancelled.";
		return false;
	}

	engine = std::move(result.engine);
	config = dumpSetup.config;

	if (result.problem)
	{
		dumpProblem = std::move(result.problem);
		error = dumpProblem->message;
		return false;
	}

	if (needsSaving || config.ToToml() != previousConfig)
		SaveConfig();

	jobProgress.Finish();
	return true;
}

bool Session::GeneratePackages(DumpProgress& jobProgress, std::string& error)
{
	if (!engine)
	{
		error = "The engine isn't set up.";
		return false;
	}

	if (!PackageGenerator::Generate(*engine, database, jobProgress))
	{
		if (jobProgress.IsCancelled())
		{
			error = "The dump was cancelled.";
			return false;
		}

		error = "Generating the packages failed. The log has the details.";
		dumpProblem = DumpRepair::Problem{ .step = "Generating the packages", .message = error };
		return false;
	}

	hasDump = true;
	return true;
}

bool Session::SaveProject(const std::filesystem::path& path, DumpProgress& progress, std::string& error)
{
	if (!hasDump)
	{
		error = "There is nothing to save yet.";
		return false;
	}

	std::error_code errorCode;
	std::filesystem::create_directories(path.parent_path(), errorCode);

	auto projectConfig = config;

	if (engine)
		projectConfig.processEventIndex = engine->ProcessEventIndex();

	if (!ProjectFile::Save(path, projectConfig, database, Names(), progress))
	{
		error = "Couldn't write " + path.string();
		return false;
	}

	return true;
}

bool Session::LoadProject(const std::filesystem::path& path, std::string& error)
{
	engine.reset();
	hasDump = false;
	dumpGeneration++;

	auto loaded = ProjectFile::Load(path, database);

	if (!loaded)
	{
		error = loaded.error();
		return false;
	}

	config = std::move(loaded->config);
	loadedNames = std::move(loaded->names);
	configPath.clear();
	configSource = ConfigSource::Loaded;
	projectDirectory = path.parent_path();
	hasDump = true;

	return true;
}

void Session::PublishDump()
{
	Workspace::Populate(database);
}

void Session::CloseProject()
{
	engine.reset();
	database.Clear();
	loadedNames.clear();
	hasDump = false;
	dumpGeneration++;

	BeginDump();

	config = EngineConfig();
	configPath.clear();
	configSource = ConfigSource::None;
	projectDirectory.clear();
}

void Session::Shutdown()
{
	CancelJob();

	if (worker.joinable())
		worker.join();

	engine.reset();
}
