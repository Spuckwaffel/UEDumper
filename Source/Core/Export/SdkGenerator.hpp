#pragma once

#include "Core/Dump/DumpProgress.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Core/Export/DecryptionWriter.hpp"
#include "Core/Export/ExportOptions.hpp"
#include "Core/Reflection/Database.hpp"

#include <cstdint>
#include <filesystem>
#include <string>

class Engine;

namespace SdkGenerator
{
	struct RuntimeTarget
	{
		uint64_t gObjectsRva = 0;
		uint64_t gNamesRva = 0;
		uint64_t gWorldRva = 0;
		uint64_t gEngineRva = 0;
		uint64_t worldSignificanceManagersRva = 0;
		int processEventIndex = -1;
		uint64_t processEventRva = 0;
		uint64_t drawTransitionRva = 0;
		std::string gObjectsModule;
		std::string gNamesModule;
		std::string gWorldModule;
		std::string gEngineModule;
		std::string worldSignificanceManagersModule;
		std::string processEventModule;
		std::string drawTransitionModule;
		int drawTransitionIndex = -1;
		DecryptionWriter::DecryptionCode decryption;
	};

	[[nodiscard]] std::string OutputFolderName(int featureFlags);

	[[nodiscard]] RuntimeTarget ResolveRuntimeTarget(const EngineConfig& config, Engine* engine);

	bool Generate(const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& outputDirectory, int featureFlags, const RuntimeTarget& runtimeTarget, const ExportOptions& options, DumpProgress& progress);

	bool GeneratePackage(const Reflection::Database& database, const Reflection::Package& package, const std::filesystem::path& outputDirectory, const ExportOptions& options);
}
