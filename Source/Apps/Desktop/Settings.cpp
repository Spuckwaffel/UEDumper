#include "Apps/Desktop/Settings.hpp"

#include "Core/Base/Logger.hpp"

#include <toml++/toml.hpp>

#include <fstream>

namespace
{
	constexpr int minimumPort = 1024;
	constexpr int maximumPort = 65535;

	std::filesystem::path settingsPath;
}

void Settings::Load(const std::filesystem::path& path)
{
	settingsPath = path;

	std::error_code error;
	if (!std::filesystem::exists(path, error))
		return;

	const auto parsed = toml::parse_file(path.string());

	if (!parsed)
	{
		const auto& parseError = parsed.error();
		const auto& position = parseError.source().begin;

		Logger::Log(LogLevel::Warning, "SETTINGS", "%s line %u, column %u: %s. Using the default settings.", path.string().c_str(), position.line, position.column, std::string(parseError.description()).c_str());

		return;
	}

	const auto& table = parsed.table();

	lightTheme = table["Interface"]["Theme"].value_or(std::string("dark")) == "light";
	showAllLogLevels = table["Interface"]["LogLevel"].value_or(std::string("normal")) == "all";
	mcpEnabled = table["Mcp"]["Enabled"].value_or(false);
	memoryProvider = table["Memory"]["Provider"].value_or(std::string());
	dumpspaceUploader = table["Dumpspace"]["Uploader"].value_or(std::string());
	dumpspaceUploads = table["Dumpspace"]["AllowUploads"].value_or(false);
	dumpspaceDownloads = table["Dumpspace"]["AllowConfigDownloads"].value_or(false);

	const auto generation = table["Generation"];
	exportOptions.sizeAsserts = generation["SizeAsserts"].value_or(true);
	exportOptions.offsetAsserts = generation["OffsetAsserts"].value_or(true);
	exportOptions.typeComments = generation["TypeComments"].value_or(true);
	exportOptions.offsetComments = generation["OffsetComments"].value_or(true);
	exportOptions.functionComments = generation["FunctionComments"].value_or(true);
	generateLanguage = Languages::FromKey(generation["Language"].value_or(std::string())).value_or(Language::Cpp);

	if (const auto output = generation["Output"].value_or(std::string()); output == "mdk" || output == "internal_sdk")
		generateOutput = output;

	const auto port = table["Mcp"]["Port"].value_or(mcpPort);

	if (port < minimumPort || port > maximumPort)
		Logger::Log(LogLevel::Warning, "SETTINGS", "Mcp.Port %d is outside %d-%d, using %d", port, minimumPort, maximumPort, mcpPort);
	else
		mcpPort = port;
}

void Settings::Save()
{
	if (settingsPath.empty())
		return;

	const toml::table table{
		{ "Interface", toml::table{ { "Theme", lightTheme ? "light" : "dark" }, { "LogLevel", showAllLogLevels ? "all" : "normal" } } },
		{ "Mcp", toml::table{ { "Enabled", mcpEnabled }, { "Port", mcpPort } } },
		{ "Memory", toml::table{ { "Provider", memoryProvider } } },
		{ "Dumpspace", toml::table{ { "Uploader", dumpspaceUploader }, { "AllowUploads", dumpspaceUploads }, { "AllowConfigDownloads", dumpspaceDownloads } } },
		{
			"Generation",
			toml::table{
				{ "SizeAsserts", exportOptions.sizeAsserts },
				{ "OffsetAsserts", exportOptions.offsetAsserts },
				{ "TypeComments", exportOptions.typeComments },
				{ "OffsetComments", exportOptions.offsetComments },
				{ "FunctionComments", exportOptions.functionComments },
				{ "Language", Languages::Get(generateLanguage).key },
				{ "Output", generateOutput },
			},
		},
	};

	std::ofstream file(settingsPath);

	if (!file)
	{
		Logger::Log(LogLevel::Warning, "SETTINGS", "Couldn't write %s", settingsPath.string().c_str());
		return;
	}

	file << table << '\n';
}
