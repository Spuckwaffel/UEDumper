#pragma once

#include "Core/Base/Platform.hpp"

#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

enum class LogLevel : int
{
	None = 0,
	Debug = 2 << 0,
	Info = 2 << 1,
	Warning = 2 << 2,
	Error = 2 << 3,
	Normal = Info | Warning | Error,
	All = Debug | Normal,
};

constexpr bool HasLogLevel(const LogLevel level, const LogLevel mask)
{
	return (static_cast<int>(level) & static_cast<int>(mask)) != 0;
}

class Logger
{
public:
	struct Entry
	{
		int index = 0;
		std::string time;
		std::string origin;
		std::string message;
		LogLevel level = LogLevel::Info;
	};

private:
	static inline std::mutex logMutex{};
	static inline std::vector<Entry> logs{};
	static inline std::vector<Entry> displayLogs{};
	static inline LogLevel logLevel = LogLevel::Normal;
#ifndef NDEBUG
	static inline LogLevel consoleLevel = LogLevel::All;
#else
	static inline LogLevel consoleLevel = LogLevel::None;
#endif
	static inline int revision = 0;

public:
	static void Log(LogLevel level, const std::string& origin, const char* format, ...) UEDUMPER_PRINTF_FORMAT(3, 4);

	static std::string LevelName(LogLevel level);

	static int GetRevision();

	static void SetLogLevel(LogLevel level);

	static void SetConsoleLevel(LogLevel level);

	static int GetEntryCount();

	static std::vector<Entry> GetEntries(int first, int count);

	static Entry GetLastEntry();

	static bool ExportToFile(const std::filesystem::path& path);
};
