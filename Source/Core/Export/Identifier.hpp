#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace Identifier
{
	[[nodiscard]] std::string Sanitize(const std::string& name, bool allowBrackets = false);

	[[nodiscard]] std::string EnumValue(std::string_view type, int64_t value);
}
