#include "Apps/Desktop/Windows/DumpspaceUploadDialog.hpp"

#include "Apps/Desktop/Platform/Window.hpp"
#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/Settings.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/Windows/WindowHelpers.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/Dumpspace/DumpspaceUpload.hpp"

#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/StringUtilities.h>

#include <algorithm>
#include <array>
#include <format>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace
{
	struct GameMatch
	{
		Rml::String name;
		Rml::String detail;
		int gameIndex = -1;
	};

	struct FileRow
	{
		Rml::String name;
		Rml::String size;
		bool isOptional = false;
		bool isIncluded = true;
	};

	using GamesResult = std::expected<std::vector<DumpspaceUpload::Game>, std::string>;

	constexpr size_t maximumGameMatches = 6;
	constexpr std::string_view configFileName = "UEDumper.toml";
	constexpr std::string_view decryptionFileName = "UEDumper.lua";
	constexpr std::array<std::string_view, 4> executableSuffixes{ "-Win64", "-WinGDK", "-Linux", "-Shipping" };

	std::vector<DumpspaceUpload::Game> games;
	std::future<GamesResult> gamesJob;
	Rml::String gamesError;

	Rml::String gameName;
	Rml::String defaultGameName;
	Rml::String engine;
	Rml::String platform;
	Rml::String uploader;
	std::vector<Rml::String> engineNames;
	std::vector<Rml::String> platformNames;

	std::vector<GameMatch> gameMatches;
	Rml::String gameState;
	bool newGame = false;

	std::vector<DumpspaceUpload::File> files;
	std::vector<FileRow> fileRows;
	Rml::String filesError;

	std::filesystem::path imagePath;
	Rml::String imageText;
	Rml::String imageError;
	std::mutex pickedImageMutex;
	std::optional<std::filesystem::path> pickedImage;

	Rml::String phase = "form";
	Rml::String formError;

	std::shared_ptr<DumpspaceUpload::Progress> progress;
	uint64_t seenRevision = 0;
	DumpspaceUpload::Status uploadStatus;

	std::string FormatSize(const uintmax_t bytes)
	{
		constexpr double kilobyte = 1000.0;

		if (bytes < 1000)
			return std::to_string(bytes) + " B";

		if (bytes < 1000 * 1000)
			return std::format("{:.1f} KB", static_cast<double>(bytes) / kilobyte);

		return std::format("{:.1f} MB", static_cast<double>(bytes) / (kilobyte * kilobyte));
	}

	std::filesystem::path DumpspaceDirectory()
	{
		return Session::ProjectDirectory() / "Dumpspace";
	}

	Rml::String DefaultGameName()
	{
		std::string name = State::projectName;

		if (name.empty() && State::process)
			name = std::filesystem::path(State::process->Name()).stem().string();

		for (const auto suffix : executableSuffixes)
		{
			const auto suffixStart = name.find(suffix);

			if (suffixStart != std::string::npos && suffixStart > 0)
				name.resize(suffixStart);
		}

		return name;
	}

	Rml::String DefaultEngine()
	{
		const auto& config = Session::Config();

		return config.version >= EngineVersion::UE5_00 ? "Unreal-Engine-5" : "Unreal-Engine-4";
	}

	void AdoptListedGameName()
	{
		if (gameName != defaultGameName)
			return;

		const auto folder = DumpspaceUpload::GameFolder(gameName);

		const auto found = std::ranges::find_if(games, [&](const DumpspaceUpload::Game& game) { return game.engine == engine && TextHelpers::EqualsIgnoreCase(game.folder, folder); });

		if (found == games.end())
			return;

		gameName = found->name;
		defaultGameName = found->name;
		State::Dirty("dsu_game");
	}

	void RefreshGame()
	{
		const auto trimmedName = Rml::StringUtilities::StripWhitespace(gameName);
		const auto* listedGame = DumpspaceUpload::FindGame(games, trimmedName, engine);

		gameMatches.clear();

		if (!listedGame && !trimmedName.empty())
		{
			const auto folder = DumpspaceUpload::GameFolder(trimmedName);

			for (size_t gameIndex = 0; gameIndex < games.size() && gameMatches.size() < maximumGameMatches; ++gameIndex)
			{
				const auto& game = games[gameIndex];

				if (!TextHelpers::ContainsIgnoreCase(game.name, trimmedName) && !TextHelpers::ContainsIgnoreCase(game.folder, folder))
					continue;

				gameMatches.push_back({
					.name = game.name,
					.detail = game.engine + " · " + TextHelpers::JoinNames(game.platforms),
					.gameIndex = static_cast<int>(gameIndex),
				});
			}
		}

		if (gamesJob.valid())
		{
			newGame = false;
			gameState = "Checking Dumpspace's game list…";
		}
		else if (!gamesError.empty())
		{
			newGame = false;
			gameState = "Dumpspace's game list couldn't be loaded (" + gamesError + "). Add an image if the game is new on Dumpspace.";
		}
		else if (trimmedName.empty())
		{
			newGame = false;
			gameState.clear();
		}
		else if (!listedGame)
		{
			newGame = true;
			gameState = gameMatches.empty() ? "New game on Dumpspace, it needs an image for its thumbnail." : "Pick the game above if it's already on Dumpspace. A new game needs an image for its thumbnail.";
		}
		else
		{
			newGame = false;

			const bool hasPlatform = std::ranges::find(listedGame->platforms, platform) != listedGame->platforms.end();

			gameState =
				hasPlatform ? "Updates " + listedGame->name + " (" + platform + ") on Dumpspace." : "Adds " + platform + " to " + listedGame->name + ", which is on Dumpspace for " + TextHelpers::JoinNames(listedGame->platforms) + ".";
		}

		State::Dirty("dsu_matches");
		State::Dirty("dsu_game_state");
		State::Dirty("dsu_new_game");
		State::Dirty("dsu_show_image");
	}

	void RefreshFiles()
	{
		auto generated = DumpspaceUpload::GeneratedFiles(DumpspaceDirectory());

		files.clear();
		fileRows.clear();
		filesError.clear();

		if (generated)
			files = std::move(*generated);
		else
			filesError = generated.error();

		for (const auto& file : files)
		{
			const bool isDecryption = file.name == decryptionFileName;

			fileRows.push_back({ .name = file.name, .size = FormatSize(file.size), .isOptional = isDecryption || file.name == configFileName, .isIncluded = !isDecryption });
		}

		State::Dirty("dsu_files");
		State::Dirty("dsu_files_error");
	}

	void SetImage(const std::filesystem::path& path)
	{
		imagePath.clear();
		imageText.clear();
		imageError.clear();

		if (!path.empty())
		{
			const auto image = DumpspaceUpload::ImageFile(path);

			if (image)
			{
				imagePath = path;
				imageText = path.filename().string() + " · " + FormatSize(image->size);
			}
			else
				imageError = image.error();
		}

		State::Dirty("dsu_image");
		State::Dirty("dsu_image_error");
	}

	void ShowStatus()
	{
		State::Dirty("dsu_phase");
		State::Dirty("dsu_step");
		State::Dirty("dsu_message");
		State::Dirty("dsu_pr_url");
		State::Dirty("dsu_failed");
	}

	void StartUpload()
	{
		DumpspaceUpload::Request request{
			.game = Rml::StringUtilities::StripWhitespace(gameName),
			.engine = engine,
			.platform = platform,
			.uploader = Rml::StringUtilities::StripWhitespace(uploader),
			.files = {},
		};

		for (size_t fileIndex = 0; fileIndex < files.size(); ++fileIndex)
		{
			if (fileRows[fileIndex].isIncluded)
				request.files.push_back(files[fileIndex]);
		}

		formError = filesError.empty() ? DumpspaceUpload::Validate(request) : filesError;

		if (formError.empty() && (newGame || !gamesError.empty()) && !imagePath.empty())
		{
			auto image = DumpspaceUpload::ImageFile(imagePath);

			if (image)
				request.files.push_back(std::move(*image));
			else
				formError = image.error();
		}
		else if (formError.empty() && newGame)
			formError = "Add an image, the game is new on Dumpspace";

		State::Dirty("dsu_form_error");

		if (!formError.empty())
			return;

		Settings::dumpspaceUploader = request.uploader;
		Settings::Save();

		uploadStatus = { .step = "Packing the files" };
		progress = std::make_shared<DumpspaceUpload::Progress>();
		seenRevision = 0;
		phase = "upload";

		ShowStatus();

		std::thread([uploadProgress = progress, request = std::move(request)] { DumpspaceUpload::Run(request, *uploadProgress); }).detach();
	}

	void CancelUpload()
	{
		if (!progress)
			return;

		progress->Cancel();

		uploadStatus = progress->Get();
		progress.reset();

		uploadStatus.finished = true;
		uploadStatus.failed = false;

		if (uploadStatus.submitted)
		{
			uploadStatus.step = "Stopped watching the upload";
			uploadStatus.message = "Dumpspace keeps working on it. The pull request shows how it goes.";
		}
		else
		{
			uploadStatus.step = "Upload cancelled";
			uploadStatus.message = "Nothing was submitted. The files that were sent expire on their own.";
		}

		phase = "done";
		ShowStatus();

		Logger::Log(LogLevel::Info, "DUMPSPACE", "%s", uploadStatus.step.c_str());
	}

	void PickImage()
	{
		Window::ShowOpenFileDialog("JPEG images", "jpg;jpeg", [](const std::filesystem::path& path)
		{
			const std::scoped_lock lock(pickedImageMutex);
			pickedImage = path;
		});
	}

	void PickGame(const int gameIndex)
	{
		if (gameIndex < 0 || gameIndex >= static_cast<int>(games.size()))
			return;

		const auto& game = games[static_cast<size_t>(gameIndex)];

		gameName = game.name;

		if (std::ranges::find(engineNames, game.engine) != engineNames.end())
			engine = game.engine;

		State::Dirty("dsu_game");
		State::Dirty("dsu_engine");

		RefreshGame();
	}

	void UploadAction(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
	{
		if (arguments.empty())
			return;

		const auto action = arguments[0].Get<Rml::String>();

		if (action == "pick" && arguments.size() > 1)
			PickGame(arguments[1].Get<int>());
		else if (action == "image")
			PickImage();
		else if (action == "upload" && phase == "form")
			StartUpload();
		else if (action == "cancel")
			CancelUpload();
		else if (action == "again")
		{
			phase = "form";
			RefreshFiles();
			RefreshGame();
			ShowStatus();
		}
		else if (action == "open_pr" && !uploadStatus.pullRequestUrl.empty())
			Window::OpenUrl(uploadStatus.pullRequestUrl);
		else if (action == "copy_pr" && !uploadStatus.pullRequestUrl.empty())
			State::CopyText(uploadStatus.pullRequestUrl, "Copied the pull request link");
	}
}

void DumpspaceUploadDialog::Bind(Rml::DataModelConstructor& constructor)
{
	for (const auto name : DumpspaceUpload::engines)
		engineNames.emplace_back(name);

	for (const auto name : DumpspaceUpload::platforms)
		platformNames.emplace_back(name);

	if (auto handle = constructor.RegisterStruct<GameMatch>())
	{
		handle.RegisterMember("name", &GameMatch::name);
		handle.RegisterMember("detail", &GameMatch::detail);
		handle.RegisterMember("index", &GameMatch::gameIndex);
	}

	if (auto handle = constructor.RegisterStruct<FileRow>())
	{
		handle.RegisterMember("name", &FileRow::name);
		handle.RegisterMember("size", &FileRow::size);
		handle.RegisterMember("optional", &FileRow::isOptional);
		handle.RegisterMember("included", &FileRow::isIncluded);
	}

	constructor.RegisterArray<std::vector<GameMatch>>();
	constructor.RegisterArray<std::vector<FileRow>>();

	constructor.Bind("dsu_phase", &phase);
	constructor.Bind("dsu_game", &gameName);
	constructor.Bind("dsu_engine", &engine);
	constructor.Bind("dsu_engines", &engineNames);
	constructor.Bind("dsu_platform", &platform);
	constructor.Bind("dsu_platforms", &platformNames);
	constructor.Bind("dsu_uploader", &uploader);
	constructor.Bind("dsu_matches", &gameMatches);
	constructor.Bind("dsu_game_state", &gameState);
	constructor.Bind("dsu_new_game", &newGame);
	constructor.Bind("dsu_files", &fileRows);
	constructor.Bind("dsu_files_error", &filesError);
	constructor.Bind("dsu_image", &imageText);
	constructor.Bind("dsu_image_error", &imageError);
	constructor.Bind("dsu_form_error", &formError);

	constructor.BindFunc("dsu_show_image", [](Rml::Variant& value) { value = newGame || !gamesError.empty(); });

	constructor.BindFunc("dsu_step", [](Rml::Variant& value) { value = uploadStatus.step; });

	constructor.BindFunc("dsu_message", [](Rml::Variant& value) { value = uploadStatus.message; });

	constructor.BindFunc("dsu_pr_url", [](Rml::Variant& value) { value = uploadStatus.pullRequestUrl; });

	constructor.BindFunc("dsu_failed", [](Rml::Variant& value) { value = uploadStatus.failed; });

	constructor.BindFunc("dsu_ready", [](Rml::Variant& value) { value = Session::HasDump() && DumpspaceUpload::GeneratedFiles(DumpspaceDirectory()).has_value(); });

	constructor.BindEventCallback("dsu", &UploadAction);
}

void DumpspaceUploadDialog::Open()
{
	if (phase == "form")
	{
		RefreshFiles();

		const auto previousDefaultGameName = defaultGameName;
		defaultGameName = DefaultGameName();

		if (gameName.empty() || gameName == previousDefaultGameName)
			gameName = defaultGameName;

		if (defaultGameName != previousDefaultGameName)
			SetImage({});

		engine = DefaultEngine();

		if (platform.empty())
			platform = platformNames.front();

		if (uploader.empty())
			uploader = Settings::dumpspaceUploader;

		formError.clear();

		if (games.empty() && !gamesJob.valid())
		{
			gamesError.clear();
			gamesJob = std::async(std::launch::async, &DumpspaceUpload::ListGames);
		}

		AdoptListedGameName();
		RefreshGame();

		State::Dirty("dsu_game");
		State::Dirty("dsu_engine");
		State::Dirty("dsu_platform");
		State::Dirty("dsu_uploader");
		State::Dirty("dsu_form_error");
	}

	State::OpenDialog("dumpspace-upload");
}

void DumpspaceUploadDialog::Update(Rml::DataModelHandle model)
{
	if (model.IsVariableDirty("open_menu"))
		model.DirtyVariable("dsu_ready");

	if (WindowHelpers::IsReady(gamesJob))
	{
		auto listed = gamesJob.get();

		if (listed)
			games = std::move(*listed);
		else
		{
			gamesError = listed.error();
			Logger::Log(LogLevel::Warning, "DUMPSPACE", "%s", listed.error().c_str());
		}

		AdoptListedGameName();
		RefreshGame();
	}

	if (model.IsVariableDirty("dsu_game") || model.IsVariableDirty("dsu_engine") || model.IsVariableDirty("dsu_platform"))
	{
		RefreshGame();

		formError.clear();
		model.DirtyVariable("dsu_form_error");
	}

	std::optional<std::filesystem::path> chosenImage;

	{
		const std::scoped_lock lock(pickedImageMutex);
		chosenImage.swap(pickedImage);
	}

	if (chosenImage)
		SetImage(*chosenImage);

	if (!progress || progress->Revision() == seenRevision)
		return;

	seenRevision = progress->Revision();
	uploadStatus = progress->Get();

	if (uploadStatus.finished)
	{
		phase = "done";
		progress.reset();

		if (State::dialog != "dumpspace-upload")
			State::ShowToast("Dumpspace upload: " + uploadStatus.step);
	}

	ShowStatus();
}
