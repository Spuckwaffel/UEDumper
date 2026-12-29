#pragma once

#include <algorithm>
#include <span>
#include <string_view>

namespace UiFiles
{
	struct File
	{
		std::string_view path;
		std::string_view contents;
	};

	std::span<const File> Files();

	[[nodiscard]] inline const File* Find(const std::string_view path)
	{
		const auto files = Files();
		const auto found = std::ranges::find(files, path, &File::path);

		return found != files.end() ? &*found : nullptr;
	}
}
