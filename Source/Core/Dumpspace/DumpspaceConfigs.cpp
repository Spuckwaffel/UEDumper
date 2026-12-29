#include "Core/Dumpspace/DumpspaceConfigs.hpp"

#include "Core/Base/Logger.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Core/System/Http.hpp"

#include <algorithm>
#include <fstream>
#include <system_error>

#include <nlohmann/json.hpp>

namespace
{
	constexpr std::string_view dataRoot = "https://raw.githubusercontent.com/Spuckwaffel/dumpspace/refs/heads/main/";
	constexpr std::string_view configFileName = "UEDumper.toml";
	constexpr std::string_view decryptionFileName = "UEDumper.lua";

	bool IsInsideDirectory(const std::filesystem::path& relativePath)
	{
		if (relativePath.empty() || relativePath.is_absolute() || relativePath.has_root_name() || relativePath.has_root_directory())
			return false;

		return std::ranges::none_of(relativePath.lexically_normal(), [](const std::filesystem::path& part) { return part == ".."; });
	}

	std::expected<void, std::string> WriteText(const std::filesystem::path& path, const std::string& text)
	{
		std::error_code errorCode;
		std::filesystem::create_directories(path.parent_path(), errorCode);

		if (errorCode)
			return std::unexpected("Couldn't create " + path.parent_path().string() + ": " + errorCode.message());

		std::ofstream file(path, std::ios::binary);
		file << text;

		if (!file)
			return std::unexpected("Couldn't write " + path.string());

		return {};
	}
}

namespace DumpspaceConfigs
{
	std::expected<std::vector<Entry>, std::string> List()
	{
		const auto gameListText = Http::Get(std::string(dataRoot) + "Games/GameList.json");
		if (!gameListText)
			return std::unexpected(gameListText.error());

		const auto gameList = nlohmann::json::parse(*gameListText, nullptr, false);
		if (gameList.is_discarded() || !gameList.contains("games") || !gameList["games"].is_array())
			return std::unexpected("Dumpspace's game list couldn't be read");

		std::vector<Entry> entries;

		for (const auto& game : gameList["games"])
		{
			if (!game.is_object() || !game.contains("platforms") || !game["platforms"].is_array())
				continue;

			const auto engine = game.value("engine", std::string());

			for (const auto& platform : game["platforms"])
			{
				if (!platform.is_object() || !platform.value("config", false))
					continue;

				const auto location = platform.value("location", std::string());

				if (engine.empty() || !IsInsideDirectory(location))
					continue;

				const auto& uploader = platform.contains("uploader") && platform["uploader"].is_object() ? platform["uploader"] : nlohmann::json::object();

				entries.push_back({
					.gameName = game.value("name", location),
					.engine = engine,
					.platform = platform.value("platform", std::string()),
					.folder = "Games/" + engine + "/" + location + "/",
					.uploader = uploader.value("name", std::string()),
					.hasDecryption = platform.value("decryption", false),
				});
			}
		}

		std::ranges::sort(entries, [](const Entry& left, const Entry& right) { return left.gameName == right.gameName ? left.platform < right.platform : left.gameName < right.gameName; });

		return entries;
	}

	std::expected<Entry, std::string> Find(const std::vector<Entry>& entries, const std::string_view game, const std::string_view platform)
	{
		std::vector<const Entry*> candidates;

		for (const auto& entry : entries)
		{
			if (TextHelpers::EqualsIgnoreCase(entry.gameName, game))
				candidates.push_back(&entry);
		}

		if (candidates.empty())
		{
			for (const auto& entry : entries)
			{
				if (TextHelpers::ContainsIgnoreCase(entry.gameName, game))
					candidates.push_back(&entry);
			}
		}

		if (candidates.empty())
			return std::unexpected("Dumpspace has no config for a game named \"" + std::string(game) + "\"");

		std::vector<std::string> gameNames;

		for (const auto* candidate : candidates)
		{
			if (std::ranges::find(gameNames, candidate->gameName) == gameNames.end())
				gameNames.push_back(candidate->gameName);
		}

		if (gameNames.size() > 1)
			return std::unexpected("\"" + std::string(game) + "\" matches " + TextHelpers::JoinNames(gameNames) + ". Use the full name.");

		std::vector<std::string> platforms;

		for (const auto* candidate : candidates)
			platforms.push_back(candidate->platform);

		if (platform.empty())
		{
			if (candidates.size() > 1)
				return std::unexpected(gameNames.front() + " has configs for " + TextHelpers::JoinNames(platforms) + ". Pick a platform.");

			return *candidates.front();
		}

		const auto found = std::ranges::find_if(candidates, [platform](const Entry* candidate) { return TextHelpers::EqualsIgnoreCase(candidate->platform, platform); });

		if (found == candidates.end())
			return std::unexpected(gameNames.front() + " has configs for " + TextHelpers::JoinNames(platforms) + ", not " + std::string(platform));

		return **found;
	}

	std::expected<Files, std::string> Download(const Entry& entry)
	{
		const auto folderUrl = std::string(dataRoot) + entry.folder;

		auto config = Http::Get(folderUrl + std::string(configFileName));
		if (!config)
			return std::unexpected(config.error());

		Files files{ std::move(*config), {} };

		if (!entry.hasDecryption)
			return files;

		auto decryption = Http::Get(folderUrl + std::string(decryptionFileName));
		if (!decryption)
			return std::unexpected(decryption.error());

		files.decryption = std::move(*decryption);

		return files;
	}

	std::expected<std::filesystem::path, std::string> Install(const Files& files, const std::filesystem::path& configDirectory, const std::string& executableStem)
	{
		auto config = EngineConfig::FromToml(files.config);
		if (!config)
			return std::unexpected("The Dumpspace config isn't a valid engine config: " + config.error());

		auto configText = files.config;

		if (!files.decryption.empty())
		{
			if (config->decryptionScript.empty())
			{
				config->decryptionScript = "Decryption/" + executableStem + ".lua";
				configText = config->ToToml();
			}

			const std::filesystem::path scriptPath(config->decryptionScript);

			if (!IsInsideDirectory(scriptPath))
				return std::unexpected("The Dumpspace config's decryption script \"" + config->decryptionScript + "\" points outside the Configs folder");

			if (auto written = WriteText(configDirectory / scriptPath, files.decryption); !written)
				return std::unexpected(written.error());
		}
		else if (!config->decryptionScript.empty())
			Logger::Log(LogLevel::Warning, "DUMPSPACE", "The config names the decryption script %s, but Dumpspace has none for it", config->decryptionScript.c_str());

		const auto configPath = configDirectory / (executableStem + ".toml");

		if (auto written = WriteText(configPath, configText); !written)
			return std::unexpected(written.error());

		return configPath;
	}
}
