#pragma once

#include "Core/Dump/DumpProgress.hpp"
#include "Core/Engine/Engine.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Core/Reflection/Database.hpp"
#include "Script/Repair/DumpRepair.hpp"

#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>

namespace Session
{
	using JobWork = std::function<bool(DumpProgress& progress, std::string& error)>;

	using JobDone = std::function<void(bool succeeded, const std::string& error)>;

	enum class ConfigSource
	{
		None,
		Loaded,
		Created,
		Unreadable,
	};

	[[nodiscard]] std::filesystem::path ConfigDirectory();

	[[nodiscard]] std::filesystem::path ConfigPathFor(const Process& process);

	ConfigSource LoadConfigFor(const Process& process);

	void DetachProcess();

	[[nodiscard]] ConfigSource GetConfigSource();

	[[nodiscard]] const std::filesystem::path& ConfigPath();

	[[nodiscard]] EngineConfig& Config();

	bool SaveConfig();

	[[nodiscard]] bool IsConfigReady();

	[[nodiscard]] bool CanDump();

	[[nodiscard]] std::filesystem::path ProjectsDirectory();

	[[nodiscard]] std::filesystem::path ProjectDirectory();

	void SetProjectDirectory(const std::filesystem::path& directory);

	[[nodiscard]] Engine* GetEngine();

	[[nodiscard]] Reflection::Database& Database();

	[[nodiscard]] const std::unordered_map<uint32_t, std::string>& Names();

	[[nodiscard]] bool HasDump();

	[[nodiscard]] uint64_t DumpGeneration();

	void RunJob(JobWork work, JobDone done);

	[[nodiscard]] bool IsBusy();

	[[nodiscard]] const DumpProgress& Progress();

	void CancelJob();

	void Update();

	void BeginDump();

	bool CreateEngine(DumpProgress& progress, std::string& error, bool ignoreProblem = false);

	bool GeneratePackages(DumpProgress& progress, std::string& error);

	[[nodiscard]] const DumpRepair::Problem* DumpProblem();

	[[nodiscard]] const EngineSetup& DumpSetup();

	std::expected<std::string, std::string> ApplyFix(const DumpRepair::Fix& fix);

	bool SaveProject(const std::filesystem::path& path, DumpProgress& progress, std::string& error);

	bool LoadProject(const std::filesystem::path& path, std::string& error);

	void PublishDump();

	void CloseProject();

	void Shutdown();
}
