#pragma once

#include "Core/Reflection/Database.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace LuaCompletion
{
	struct Suggestion
	{
		std::string name;
		std::string detail;
		std::string origin;
		std::string arguments;
	};

	struct Suggestions
	{
		size_t start = 0;
		bool canUseLibrary = false;
		std::vector<Suggestion> entries;
	};

	[[nodiscard]] Suggestions Find(std::string_view source, size_t cursor, const Reflection::Database* database, bool isDecryption);
}
