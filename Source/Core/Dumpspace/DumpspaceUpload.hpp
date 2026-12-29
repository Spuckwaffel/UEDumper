#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace DumpspaceUpload
{
	inline constexpr std::array<std::string_view, 3> engines{ "Unreal-Engine-3", "Unreal-Engine-4", "Unreal-Engine-5" };

	inline constexpr std::array<std::string_view, 6> platforms{ "Steam", "Epic", "Xbox", "Official", "Android", "iOS" };

	inline constexpr std::string_view imageFileName = "image.jpg";

	struct Game
	{
		std::string name;
		std::string engine;
		std::string folder;
		std::vector<std::string> platforms;
	};

	struct File
	{
		std::string name;
		std::filesystem::path path;
		uintmax_t size = 0;
	};

	struct Request
	{
		std::string game;
		std::string engine;
		std::string platform;
		std::string uploader;
		std::vector<File> files;
	};

	struct Status
	{
		std::string step;
		std::string status;
		std::string message;
		std::string pullRequestUrl;
		bool submitted = false;
		bool finished = false;
		bool failed = false;
	};

	class Progress
	{
	public:
		void Set(Status status);

		[[nodiscard]] Status Get() const;

		[[nodiscard]] uint64_t Revision() const { return revision.load(); }

		void Cancel();

		[[nodiscard]] bool IsCancelled() const { return cancelled.load(); }

		bool Wait(std::chrono::seconds duration);

	private:
		mutable std::mutex mutex;
		std::condition_variable cancelSignal;
		Status status;
		std::atomic<uint64_t> revision = 0;
		std::atomic<bool> cancelled = false;
	};

	[[nodiscard]] std::expected<std::vector<Game>, std::string> ListGames();

	[[nodiscard]] std::string GameFolder(std::string_view game);

	[[nodiscard]] const Game* FindGame(const std::vector<Game>& games, std::string_view game, std::string_view engine);

	[[nodiscard]] std::expected<std::vector<File>, std::string> GeneratedFiles(const std::filesystem::path& dumpspaceDirectory);

	[[nodiscard]] std::expected<File, std::string> ImageFile(const std::filesystem::path& path);

	[[nodiscard]] std::string Validate(const Request& request);

	void Run(const Request& request, Progress& progress);
}
