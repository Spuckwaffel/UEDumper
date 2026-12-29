#pragma once

#include "Core/Dump/DumpProgress.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Core/Export/DecryptionWriter.hpp"
#include "Core/Export/ExportOptions.hpp"
#include "Core/Reflection/Database.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace MdkGenerator
{
	struct TestTarget
	{
		std::string processName;
		uint64_t gWorldRva = 0;
		uint64_t gEngineRva = 0;
		uint64_t gObjectsRva = 0;
		uint64_t gNamesRva = 0;
		uint64_t worldSignificanceManagersRva = 0;
		std::string gWorldModule;
		std::string gEngineModule;
		std::string gObjectsModule;
		std::string gNamesModule;
		std::string worldSignificanceManagersModule;
		DecryptionWriter::DecryptionCode decryption;
	};

	void WarnUnusedFieldHooks(const Reflection::Database& database, const std::vector<std::string>& fieldHooks);

	[[nodiscard]] int WorldLevelCollectionsOffset(const Reflection::Database& database);

	bool Generate(const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& outputDirectory, const TestTarget& testTarget, const ExportOptions& options, DumpProgress& progress);
}
