#include "Core/Dumpspace/DumpspaceUpload.hpp"

#include "Core/Base/Logger.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/System/Gzip.hpp"
#include "Core/System/Http.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <system_error>

#include <nlohmann/json.hpp>

namespace
{
	constexpr std::string_view serviceRoot = "https://dumpspace-uploader.voidie-dumpspace.workers.dev";
	constexpr std::string_view gameListUrl = "https://raw.githubusercontent.com/Spuckwaffel/dumpspace/refs/heads/main/Games/GameList.json";

	constexpr std::array<std::string_view, 4> requiredFileNames{ "ClassesInfo.json", "EnumsInfo.json", "OffsetsInfo.json", "StructsInfo.json" };
	constexpr std::array<std::string_view, 3> optionalFileNames{ "FunctionsInfo.json", "UEDumper.toml", "UEDumper.lua" };

	constexpr std::array<std::string_view, 22> reservedNames{
		"CON",
		"PRN",
		"AUX",
		"NUL",
		"COM1",
		"COM2",
		"COM3",
		"COM4",
		"COM5",
		"COM6",
		"COM7",
		"COM8",
		"COM9",
		"LPT1",
		"LPT2",
		"LPT3",
		"LPT4",
		"LPT5",
		"LPT6",
		"LPT7",
		"LPT8",
		"LPT9",
	};

	constexpr uintmax_t megabyte = 1000 * 1000;
	constexpr uintmax_t maximumPackedFileBytes = 25 * megabyte;
	constexpr uintmax_t maximumPackedUploadBytes = 90 * megabyte;
	constexpr uintmax_t maximumUnpackedFileBytes = 95 * megabyte;

	constexpr size_t maximumGameNameLength = 100;
	constexpr size_t minimumUploaderLength = 2;
	constexpr size_t maximumUploaderLength = 39;

	constexpr int httpOk = 200;
	constexpr int httpCreated = 201;
	constexpr int httpAccepted = 202;
	constexpr int httpTooManyRequests = 429;

	constexpr auto pollInterval = std::chrono::seconds(10);
	constexpr auto rateLimitWait = std::chrono::seconds(60);
	constexpr int maximumRateLimitRetries = 3;
	constexpr int maximumPollFailures = 3;
	constexpr auto watchDuration = std::chrono::minutes(16);

	bool EndsWithIgnoreCase(const std::string_view text, const std::string_view ending)
	{
		return text.size() >= ending.size() && TextHelpers::EqualsIgnoreCase(text.substr(text.size() - ending.size()), ending);
	}

	std::string StringField(const nlohmann::json& document, const char* key)
	{
		if (!document.is_object())
			return {};

		const auto found = document.find(key);

		return found != document.end() && found->is_string() ? found->get<std::string>() : std::string();
	}

	std::string ErrorMessage(const Http::Response& response)
	{
		const auto document = nlohmann::json::parse(response.body, nullptr, false);
		const auto message = StringField(document, "error");

		if (!message.empty())
			return message;

		return "Dumpspace answered with HTTP status " + std::to_string(response.status);
	}

	std::expected<std::string, std::string> ReadFile(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file)
			return std::unexpected("Couldn't open " + path.string());

		std::string contents((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

		if (file.bad())
			return std::unexpected("Couldn't read " + path.string());

		return contents;
	}

	std::string StepFor(const std::string_view status)
	{
		if (status == "waiting-for-files")
			return "Waiting for the files";

		if (status == "queued")
			return "Waiting for GitHub";

		if (status == "processing")
			return "Checking the files";

		if (status == "opened")
			return "Dumpspace checks running";

		if (status == "merged")
			return "On Dumpspace";

		if (status == "rejected")
			return "Rejected";

		if (status == "failed")
			return "Upload failed";

		return std::string(status);
	}

	void ApplyStatus(DumpspaceUpload::Status& status, const nlohmann::json& document)
	{
		status.status = StringField(document, "status");
		status.message = StringField(document, "message");
		status.step = StepFor(status.status);

		if (document.contains("pullRequest"))
		{
			const auto pullRequestUrl = StringField(document["pullRequest"], "url");

			if (!pullRequestUrl.empty())
				status.pullRequestUrl = pullRequestUrl;
		}

		status.failed = status.status == "rejected" || status.status == "failed";
		status.finished = status.failed || status.status == "merged";
	}

	std::expected<Http::Response, std::string> SendToDumpspace(
		const std::string_view method, const std::string& url, const std::string& body, const std::string& contentType, DumpspaceUpload::Status& status, DumpspaceUpload::Progress& progress)
	{
		for (int attempt = 0;; ++attempt)
		{
			auto response = Http::Send(method, url, body, contentType);

			if (!response || response->status != httpTooManyRequests || attempt == maximumRateLimitRetries)
				return response;

			const auto step = status.step;

			status.step = "Dumpspace is busy, trying again in a minute";
			progress.Set(status);

			if (!progress.Wait(rateLimitWait))
				return std::unexpected("The upload was cancelled");

			status.step = step;
			progress.Set(status);
		}
	}
}

namespace DumpspaceUpload
{
	void Progress::Set(Status newStatus)
	{
		{
			const std::scoped_lock lock(mutex);
			status = std::move(newStatus);
		}

		++revision;
	}

	Status Progress::Get() const
	{
		const std::scoped_lock lock(mutex);

		return status;
	}

	void Progress::Cancel()
	{
		{
			const std::scoped_lock lock(mutex);
			cancelled = true;
		}

		cancelSignal.notify_all();
	}

	bool Progress::Wait(const std::chrono::seconds duration)
	{
		std::unique_lock lock(mutex);

		return !cancelSignal.wait_for(lock, duration, [this] { return cancelled.load(); });
	}

	std::expected<std::vector<Game>, std::string> ListGames()
	{
		const auto gameListText = Http::Get(std::string(gameListUrl));
		if (!gameListText)
			return std::unexpected(gameListText.error());

		const auto gameList = nlohmann::json::parse(*gameListText, nullptr, false);
		if (gameList.is_discarded() || !gameList.contains("games") || !gameList["games"].is_array())
			return std::unexpected("Dumpspace's game list couldn't be read");

		std::vector<Game> games;

		for (const auto& entry : gameList["games"])
		{
			if (!entry.is_object() || !entry.contains("platforms") || !entry["platforms"].is_array())
				continue;

			Game game{ .name = StringField(entry, "name"), .engine = StringField(entry, "engine") };

			for (const auto& platform : entry["platforms"])
			{
				const auto location = StringField(platform, "location");
				const auto folderEnd = location.find('/');

				if (folderEnd == std::string::npos)
					continue;

				if (game.folder.empty())
					game.folder = location.substr(0, folderEnd);

				game.platforms.push_back(StringField(platform, "platform"));
			}

			if (!game.name.empty() && !game.engine.empty() && !game.folder.empty())
				games.push_back(std::move(game));
		}

		std::ranges::sort(games, {}, &Game::name);

		return games;
	}

	std::string GameFolder(const std::string_view game)
	{
		std::string folder(game);
		std::ranges::replace(folder, ' ', '-');

		return folder;
	}

	const Game* FindGame(const std::vector<Game>& games, const std::string_view game, const std::string_view engine)
	{
		const auto folder = GameFolder(game);

		const auto found = std::ranges::find_if(games, [&](const Game& candidate) { return candidate.engine == engine && candidate.folder == folder; });

		return found != games.end() ? &*found : nullptr;
	}

	std::expected<std::vector<File>, std::string> GeneratedFiles(const std::filesystem::path& dumpspaceDirectory)
	{
		std::vector<File> files;
		std::string missingNames;

		const auto addFile = [&](const std::string_view name, const bool required)
		{
			const auto path = dumpspaceDirectory / name;

			std::error_code errorCode;
			const auto size = std::filesystem::is_regular_file(path, errorCode) ? std::filesystem::file_size(path, errorCode) : 0;

			if (!errorCode && size > 0)
			{
				files.push_back({ .name = std::string(name), .path = path, .size = size });
				return;
			}

			if (required)
				missingNames += (missingNames.empty() ? "" : ", ") + std::string(name);
		};

		for (const auto name : requiredFileNames)
			addFile(name, true);

		for (const auto name : optionalFileNames)
			addFile(name, false);

		if (!missingNames.empty())
			return std::unexpected("Generate the Dumpspace files first, " + missingNames + (missingNames.contains(',') ? " are" : " is") + " missing");

		return files;
	}

	std::expected<File, std::string> ImageFile(const std::filesystem::path& path)
	{
		constexpr std::array<unsigned char, 3> jpegSignature{ 0xFF, 0xD8, 0xFF };

		std::ifstream file(path, std::ios::binary);
		if (!file)
			return std::unexpected("Couldn't open " + path.string());

		std::array<unsigned char, jpegSignature.size()> signature{};
		file.read(reinterpret_cast<char*>(signature.data()), static_cast<std::streamsize>(signature.size()));

		if (!file || signature != jpegSignature)
			return std::unexpected(path.filename().string() + " isn't a JPEG image");

		std::error_code errorCode;
		const auto size = std::filesystem::file_size(path, errorCode);

		if (errorCode)
			return std::unexpected("Couldn't read " + path.string() + ": " + errorCode.message());

		return File{ .name = std::string(imageFileName), .path = path, .size = size };
	}

	std::string Validate(const Request& request)
	{
		const auto& game = request.game;

		if (game.empty())
			return "Enter the game's name";

		if (game.size() > maximumGameNameLength)
			return "The game's name can have up to 100 characters";

		if (game.find_first_of(R"(<>:"\|?*/)") != std::string::npos)
			return R"(The game's name can't contain < > : " \ | ? * /)";

		if (game.front() == '.')
			return "The game's name can't start with a period";

		if (game.back() == ' ' || game.back() == '.')
			return "The game's name can't end with a space or a period";

		const auto folder = GameFolder(game);

		if (std::ranges::any_of(reservedNames, [&](const std::string_view reserved) { return TextHelpers::EqualsIgnoreCase(folder, reserved); }))
			return "\"" + game + "\" is a reserved name on Windows";

		if (std::ranges::any_of(platforms, [&](const std::string_view platform) { return EndsWithIgnoreCase(folder, "-" + std::string(platform)); }))
			return "Leave the platform out of the game's name and pick it as the platform";

		if (std::ranges::find(engines, request.engine) == engines.end())
			return "Pick the engine";

		if (std::ranges::find(platforms, request.platform) == platforms.end())
			return "Pick the platform";

		const auto& uploader = request.uploader;

		if (uploader.size() < minimumUploaderLength || uploader.size() > maximumUploaderLength)
			return "Your name needs 2 to 39 characters";

		const auto isNameCharacter = [](const unsigned char character) { return std::isalnum(character) || character == ' ' || character == '.' || character == '-' || character == '_'; };

		if (!std::ranges::all_of(uploader, isNameCharacter))
			return "Your name can only have letters, numbers, spaces, dots, dashes and underscores";

		if (!std::isalnum(static_cast<unsigned char>(uploader.front())))
			return "Your name has to start with a letter or a number";

		return {};
	}

	void Run(const Request& request, Progress& progress)
	{
		Status status;

		const auto report = [&](std::string step)
		{
			status.step = std::move(step);
			progress.Set(status);
		};

		const auto fail = [&](const std::string& message)
		{
			if (progress.IsCancelled())
				return;

			status.step = "Upload failed";
			status.message = message;
			status.finished = true;
			status.failed = true;
			progress.Set(status);

			Logger::Log(LogLevel::Error, "DUMPSPACE", "Uploading %s to Dumpspace failed: %s", request.game.c_str(), message.c_str());
		};

		Logger::Log(LogLevel::Info, "DUMPSPACE", "Uploading %s (%s, %s) to Dumpspace", request.game.c_str(), request.engine.c_str(), request.platform.c_str());

		report("Packing the files");

		std::vector<std::string> packedFiles;
		auto fileList = nlohmann::json::array();
		uintmax_t packedUploadBytes = 0;

		for (const auto& file : request.files)
		{
			const auto contents = ReadFile(file.path);
			if (!contents)
				return fail(contents.error());

			if (contents->size() > maximumUnpackedFileBytes)
				return fail(file.name + " is bigger than 95 MB");

			auto packed = Gzip::Compress(*contents);
			if (!packed)
				return fail("Packing " + file.name + " failed: " + packed.error());

			if (packed->size() > maximumPackedFileBytes)
				return fail(file.name + " is bigger than 25 MB packed");

			packedUploadBytes += packed->size();
			fileList.push_back({ { "name", file.name }, { "size", packed->size() } });
			packedFiles.push_back(std::move(*packed));
		}

		if (packedUploadBytes > maximumPackedUploadBytes)
			return fail("The files are bigger than 90 MB packed");

		if (progress.IsCancelled())
			return;

		report("Starting the upload");

		const nlohmann::json startBody{
			{ "game", request.game },
			{ "engine", request.engine },
			{ "platform", request.platform },
			{ "uploader", request.uploader },
			{ "files", std::move(fileList) },
		};

		const auto started = SendToDumpspace("POST", std::string(serviceRoot) + "/uploads", startBody.dump(), "application/json", status, progress);
		if (!started)
			return fail(started.error());

		if (started->status != httpCreated)
			return fail(ErrorMessage(*started));

		const auto upload = nlohmann::json::parse(started->body, nullptr, false);
		const auto uploadId = StringField(upload, "id");
		const auto submitUrl = StringField(upload, "submit");

		if (uploadId.empty() || submitUrl.empty() || !upload.contains("files") || !upload["files"].is_object())
			return fail("Dumpspace's answer to the upload couldn't be read");

		Logger::Log(LogLevel::Info, "DUMPSPACE", "Started Dumpspace upload %s", uploadId.c_str());

		for (size_t fileIndex = 0; fileIndex < request.files.size(); ++fileIndex)
		{
			if (progress.IsCancelled())
				return;

			const auto& fileName = request.files[fileIndex].name;
			const auto fileUrl = StringField(upload["files"], fileName.c_str());

			if (fileUrl.empty())
				return fail("Dumpspace gave no address for " + fileName);

			report("Sending " + fileName + " (" + std::to_string(fileIndex + 1) + " of " + std::to_string(request.files.size()) + ")");

			const auto stored = SendToDumpspace("PUT", fileUrl, packedFiles[fileIndex], "application/gzip", status, progress);
			if (!stored)
				return fail(stored.error());

			if (stored->status != httpOk)
				return fail(ErrorMessage(*stored));
		}

		if (progress.IsCancelled())
			return;

		report("Submitting");

		const auto submitted = SendToDumpspace("POST", submitUrl, {}, {}, status, progress);
		if (!submitted)
			return fail(submitted.error());

		if (submitted->status != httpAccepted)
			return fail(ErrorMessage(*submitted));

		status.submitted = true;
		ApplyStatus(status, nlohmann::json::parse(submitted->body, nullptr, false));
		progress.Set(status);

		const auto statusUrl = std::string(serviceRoot) + "/uploads/" + uploadId;
		const auto watchStart = std::chrono::steady_clock::now();
		int pollFailures = 0;

		while (!status.finished)
		{
			if (!progress.Wait(pollInterval))
				return;

			const auto polled = SendToDumpspace("GET", statusUrl, {}, {}, status, progress);

			if (!polled || polled->status != httpOk)
			{
				if (++pollFailures >= maximumPollFailures)
					return fail(polled ? ErrorMessage(*polled) : polled.error());

				continue;
			}

			pollFailures = 0;

			ApplyStatus(status, nlohmann::json::parse(polled->body, nullptr, false));

			if (!status.finished && std::chrono::steady_clock::now() - watchStart > watchDuration)
			{
				if (status.status != "opened")
					return fail(status.message.empty() ? "Dumpspace didn't finish the upload in time" : status.message);

				status.step = "Waiting for a review";
				status.message += (status.message.empty() ? "" : "\n\n") + std::string("Dumpspace stopped watching the pull request, it's waiting for a manual review on GitHub.");
				status.finished = true;
			}

			progress.Set(status);
		}

		if (progress.IsCancelled())
			return;

		const auto logLevel = status.failed ? LogLevel::Error : LogLevel::Info;
		Logger::Log(logLevel, "DUMPSPACE", "Dumpspace upload of %s: %s. %s", request.game.c_str(), status.step.c_str(), status.message.c_str());
	}
}
