#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace LuaText
{
	struct Token
	{
		std::string text;
		std::string style;
	};

	[[nodiscard]] std::vector<std::vector<Token>> Highlight(std::string_view source);
}
