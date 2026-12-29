#pragma once

#include <span>
#include <string_view>

namespace LanguageTemplate
{
	struct File
	{
		std::string_view path;
		std::string_view contents;
	};

	std::span<const File> Files();
}
