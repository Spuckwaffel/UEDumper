#include "Core/Export/ExportHelpers.hpp"

#include <format>

namespace ExportHelpers
{
	std::string SignedHex(const int64_t value)
	{
		return value < 0 ? std::format("-0x{:X}", -value) : std::format("0x{:X}", value);
	}

	void WriteCredits(std::ostream& stream)
	{
		stream << R"(
/********************************************************
*                                                       *
*   Package generated using UEDumper by Spuckwaffel.    *
*                                                       *
********************************************************/

)";
	}

	bool PrepareDirectory(const std::filesystem::path& directory, const std::string& logOrigin)
	{
		std::error_code errorCode;
		std::filesystem::remove_all(directory, errorCode);
		std::filesystem::create_directories(directory, errorCode);

		if (errorCode)
		{
			Logger::Log(LogLevel::Error, logOrigin, "Failed to create directory %s: %s", directory.string().c_str(), errorCode.message().c_str());
			return false;
		}

		return true;
	}
}
