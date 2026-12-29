#pragma once

#include <expected>
#include <string>
#include <string_view>

namespace Gzip
{
	[[nodiscard]] std::expected<std::string, std::string> Compress(std::string_view data);
}
