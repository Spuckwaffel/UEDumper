#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace DumpspaceConfigs
{
	struct Entry
	{
		std::string gameName;
		std::string engine;
		std::string platform;
		std::string folder;
		std::string uploader;
		bool hasDecryption = false;
	};

	struct Files
	{
		std::string config;
		std::string decryption;
	};

	[[nodiscard]] std::expected<std::vector<Entry>, std::string> List();

	[[nodiscard]] std::expected<Entry, std::string> Find(const std::vector<Entry>& entries, std::string_view game, std::string_view platform);

	[[nodiscard]] std::expected<Files, std::string> Download(const Entry& entry);

	[[nodiscard]] std::expected<std::filesystem::path, std::string> Install(const Files& files, const std::filesystem::path& configDirectory, const std::string& executableStem);
}
