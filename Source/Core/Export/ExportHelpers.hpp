#pragma once

#include "Core/Base/Logger.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <string>
#include <system_error>

namespace ExportHelpers
{
	[[nodiscard]] std::string SignedHex(int64_t value);

	void WriteCredits(std::ostream& stream);

	[[nodiscard]] bool PrepareDirectory(const std::filesystem::path& directory, const std::string& logOrigin);

	template <typename Files>
	[[nodiscard]] bool WriteTemplate(const std::filesystem::path& root, const Files& files, const std::string& logOrigin)
	{
		for (const auto& file : files)
		{
			const auto path = root / std::filesystem::path(file.path);

			std::error_code errorCode;
			std::filesystem::create_directories(path.parent_path(), errorCode);

			std::ofstream stream(path, std::ios::binary);
			if (!stream)
			{
				Logger::Log(LogLevel::Error, logOrigin, "Failed to open %s", path.string().c_str());
				return false;
			}

			stream.write(file.contents.data(), static_cast<std::streamsize>(file.contents.size()));
			stream.close();

			if (path.extension() == ".sh")
				std::filesystem::permissions(path, std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec | std::filesystem::perms::others_exec, std::filesystem::perm_options::add, errorCode);
		}

		return true;
	}
}
