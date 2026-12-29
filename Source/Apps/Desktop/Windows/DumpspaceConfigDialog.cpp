#include "Apps/Desktop/Windows/DumpspaceConfigDialog.hpp"

#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/Windows/DumpspaceAccess.hpp"
#include "Apps/Desktop/Windows/WindowHelpers.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/Dumpspace/DumpspaceConfigs.hpp"

#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/StringUtilities.h>

#include <filesystem>
#include <future>
#include <optional>
#include <ranges>
#include <string_view>

namespace
{
	struct ConfigRow
	{
		Rml::String game;
		Rml::String platform;
		Rml::String engine;
		Rml::String uploader;
		bool hasDecryption = false;
		int entryIndex = 0;
	};

	using ListResult = std::expected<std::vector<DumpspaceConfigs::Entry>, std::string>;
	using DownloadResult = std::expected<DumpspaceConfigs::Files, std::string>;

	std::vector<DumpspaceConfigs::Entry> entries;
	std::vector<ConfigRow> configRows;
	Rml::String configFilter;
	Rml::String listStatus;

	int selectedIndex = -1;
	Rml::String previewTab = "config";
	Rml::String previewStatus;
	std::vector<Rml::String> previewLines;
	std::optional<DumpspaceConfigs::Files> selectedFiles;

	std::future<ListResult> listJob;
	std::future<DownloadResult> downloadJob;
	int downloadingIndex = -1;

	Rml::String EngineShortName(const std::string& engineFolder)
	{
		if (engineFolder == "Unreal-Engine-5")
			return "UE5";

		if (engineFolder == "Unreal-Engine-4")
			return "UE4";

		if (engineFolder == "Unreal-Engine-3")
			return "UE3";

		return engineFolder;
	}

	void DirtyPreview()
	{
		previewLines.clear();

		if (selectedFiles)
		{
			const std::string_view previewText = previewTab == "decryption" ? selectedFiles->decryption : selectedFiles->config;

			for (const auto line : std::views::split(previewText, '\n'))
			{
				std::string lineText(line.begin(), line.end());

				if (lineText.ends_with('\r'))
					lineText.pop_back();

				previewLines.push_back(lineText.empty() ? Rml::String(" ") : std::move(lineText));
			}
		}

		State::Dirty("ds_selected");
		State::Dirty("ds_tab");
		State::Dirty("ds_preview_lines");
		State::Dirty("ds_preview_status");
		State::Dirty("ds_has_decryption");
		State::Dirty("ds_can_use");
	}

	void RefreshRows()
	{
		const auto filter = Rml::StringUtilities::StripWhitespace(configFilter);

		configRows.clear();

		for (size_t index = 0; index < entries.size(); index++)
		{
			const auto& entry = entries[index];

			if (!filter.empty() && !TextHelpers::ContainsIgnoreCase(entry.gameName, filter) && !TextHelpers::ContainsIgnoreCase(entry.platform, filter) && !TextHelpers::ContainsIgnoreCase(entry.uploader, filter))
				continue;

			configRows.push_back({ entry.gameName, entry.platform, EngineShortName(entry.engine), entry.uploader, entry.hasDecryption, static_cast<int>(index) });
		}

		State::Dirty("ds_rows");
		State::Dirty("ds_count_text");
	}

	void StartList()
	{
		entries.clear();
		RefreshRows();

		selectedIndex = -1;
		selectedFiles.reset();
		previewStatus.clear();
		DirtyPreview();

		listStatus = "Loading the game list from Dumpspace…";
		State::Dirty("ds_list_status");

		listJob = std::async(std::launch::async, &DumpspaceConfigs::List);
	}

	void SelectEntry(const int entryIndex)
	{
		selectedIndex = entryIndex;
		selectedFiles.reset();
		previewTab = "config";
		previewStatus = "Downloading the config…";
		DirtyPreview();
	}

	void StartDownload(const int entryIndex)
	{
		downloadingIndex = entryIndex;
		downloadJob = std::async(std::launch::async, [entry = entries[static_cast<size_t>(entryIndex)]] { return DumpspaceConfigs::Download(entry); });
	}

	std::filesystem::path TargetConfigPath()
	{
		return State::process ? Session::ConfigPathFor(*State::process) : std::filesystem::path();
	}

	void UseSelectedConfig()
	{
		if (!selectedFiles || selectedIndex < 0 || !State::process)
			return;

		const auto& entry = entries[static_cast<size_t>(selectedIndex)];
		const auto executableStem = TargetConfigPath().stem().string();

		const auto installed = DumpspaceConfigs::Install(*selectedFiles, Session::ConfigDirectory(), executableStem);

		if (!installed)
		{
			previewStatus = installed.error();
			State::Dirty("ds_preview_status");

			Logger::Log(LogLevel::Error, "DUMPSPACE", "%s", installed.error().c_str());
			return;
		}

		Logger::Log(LogLevel::Info, "DUMPSPACE", "Saved the Dumpspace config of %s (%s) as %s", entry.gameName.c_str(), entry.platform.c_str(), installed->string().c_str());

		Session::LoadConfigFor(*State::process);

		State::CloseDialog();
		State::Model().DirtyAllVariables();
		State::ShowToast("Loaded the Dumpspace config of " + entry.gameName);
	}

	void ShowConfigs()
	{
		configFilter.clear();
		State::Dirty("ds_filter");

		if (entries.empty() && !listJob.valid())
			StartList();
		else
			RefreshRows();

		State::OpenDialog("dumpspace-configs");
	}

	void DumpspaceAction(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
	{
		if (arguments.empty())
			return;

		const auto action = arguments[0].Get<Rml::String>();

		if (action == "open")
			DumpspaceAccess::Require(DumpspaceAccess::Feature::ConfigDownloads, &ShowConfigs);
		else if (action == "refresh" && !listJob.valid())
			StartList();
		else if (action == "select" && arguments.size() > 1)
		{
			const int entryIndex = arguments[1].Get<int>();

			if (entryIndex < 0 || entryIndex >= static_cast<int>(entries.size()) || entryIndex == selectedIndex)
				return;

			SelectEntry(entryIndex);

			if (!downloadJob.valid())
				StartDownload(entryIndex);
		}
		else if (action == "tab" && arguments.size() > 1)
		{
			previewTab = arguments[1].Get<Rml::String>();
			DirtyPreview();
		}
		else if (action == "use")
			UseSelectedConfig();
	}
}

void DumpspaceConfigDialog::Bind(Rml::DataModelConstructor& constructor)
{
	if (auto handle = constructor.RegisterStruct<ConfigRow>())
	{
		handle.RegisterMember("game", &ConfigRow::game);
		handle.RegisterMember("platform", &ConfigRow::platform);
		handle.RegisterMember("engine", &ConfigRow::engine);
		handle.RegisterMember("uploader", &ConfigRow::uploader);
		handle.RegisterMember("script", &ConfigRow::hasDecryption);
		handle.RegisterMember("index", &ConfigRow::entryIndex);
	}

	constructor.RegisterArray<std::vector<ConfigRow>>();

	constructor.Bind("ds_rows", &configRows);
	constructor.Bind("ds_filter", &configFilter);
	constructor.Bind("ds_list_status", &listStatus);
	constructor.Bind("ds_selected", &selectedIndex);
	constructor.Bind("ds_tab", &previewTab);
	constructor.Bind("ds_preview_status", &previewStatus);

	constructor.Bind("ds_preview_lines", &previewLines);

	constructor.BindFunc("ds_has_decryption", [](Rml::Variant& value) { value = selectedFiles && !selectedFiles->decryption.empty(); });

	constructor.BindFunc("ds_can_use", [](Rml::Variant& value) { value = selectedFiles.has_value() && State::process.has_value(); });

	constructor.BindFunc("ds_count_text", [](Rml::Variant& value) { value = std::to_string(configRows.size()) + " of " + std::to_string(entries.size()) + " configs"; });

	constructor.BindFunc("ds_target_text", [](Rml::Variant& value)
	{
		const auto targetPath = TargetConfigPath();

		if (targetPath.empty())
		{
			value = Rml::String("Attach to the game to use a config");
			return;
		}

		std::error_code errorCode;
		const bool replaces = std::filesystem::exists(targetPath, errorCode);

		value = "Saves as Configs/" + targetPath.filename().string() + (replaces ? ", replacing the existing file" : "");
	});

	constructor.BindEventCallback("dumpspace", &DumpspaceAction);
}

void DumpspaceConfigDialog::Update(Rml::DataModelHandle model)
{
	if (model.IsVariableDirty("ds_filter"))
		RefreshRows();

	if (WindowHelpers::IsReady(listJob))
	{
		auto listed = listJob.get();

		if (listed)
		{
			entries = std::move(*listed);
			listStatus.clear();
		}
		else
		{
			listStatus = listed.error();
			Logger::Log(LogLevel::Error, "DUMPSPACE", "%s", listed.error().c_str());
		}

		State::Dirty("ds_list_status");
		RefreshRows();
	}

	if (WindowHelpers::IsReady(downloadJob))
	{
		auto downloaded = downloadJob.get();

		if (downloadingIndex != selectedIndex)
		{
			if (selectedIndex >= 0)
				StartDownload(selectedIndex);

			return;
		}

		if (downloaded)
		{
			selectedFiles = std::move(*downloaded);
			previewStatus.clear();
		}
		else
		{
			previewStatus = downloaded.error();
			Logger::Log(LogLevel::Error, "DUMPSPACE", "%s", downloaded.error().c_str());
		}

		DirtyPreview();
	}
}
