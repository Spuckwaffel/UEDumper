#include "Core/Engine/EngineVersion.hpp"

#include <array>

namespace
{
	constexpr std::array versionNames{
		"4.0",
		"4.1",
		"4.2",
		"4.3",
		"4.4",
		"4.5",
		"4.6",
		"4.7",
		"4.8",
		"4.9",
		"4.10",
		"4.11",
		"4.12",
		"4.13",
		"4.14",
		"4.15",
		"4.16",
		"4.17",
		"4.18",
		"4.19",
		"4.20",
		"4.21",
		"4.22",
		"4.23",
		"4.24",
		"4.25",
		"4.26",
		"4.27",
		"5.0",
		"5.1",
		"5.2",
		"5.3",
		"5.4",
		"5.5",
		"5.6",
		"5.7",
		"5.8",
		"5.9",
		"6.0",
	};
}

std::string_view EngineVersionName(const EngineVersion version)
{
	return versionNames[static_cast<size_t>(version)];
}

std::optional<EngineVersion> ParseEngineVersion(std::string_view text)
{
	if (text.ends_with(".0") && text.size() > 3)
		text.remove_suffix(2);

	for (size_t index = 0; index < versionNames.size(); index++)
	{
		if (text == versionNames[index])
			return static_cast<EngineVersion>(index);
	}

	return std::nullopt;
}
