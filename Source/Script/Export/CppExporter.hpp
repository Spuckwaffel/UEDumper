#pragma once

#include "Core/Reflection/Database.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace CppExporter
{
	enum class Target
	{
		Mdk,
		Sdk,
	};

	struct WriteRequest
	{
		std::string scriptName;
		uint64_t gWorldRva = 0;
		std::string gWorldModule;
		bool mdk = false;
		bool sdk = false;
	};

	[[nodiscard]] std::string ScriptName(const std::filesystem::path& scriptPath);

	[[nodiscard]] std::expected<std::string, std::string> Export(std::string_view source, const Reflection::Database& database, Target target, const std::string& scriptName);

	[[nodiscard]] std::string Runtime(Target target, uint64_t gWorldRva, const std::string& gWorldModule);

	[[nodiscard]] std::expected<std::vector<std::filesystem::path>, std::string> Write(std::string_view source, const Reflection::Database& database, const std::filesystem::path& projectDirectory, const WriteRequest& request);
}
