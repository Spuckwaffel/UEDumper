#include "Core/System/BytePattern.hpp"

#include <algorithm>
#include <charconv>
#include <format>

std::optional<BytePattern> BytePattern::Parse(std::string_view text)
{
	BytePattern pattern;

	while (!text.empty())
	{
		const size_t tokenStart = text.find_first_not_of(" \t");
		if (tokenStart == std::string_view::npos)
			break;

		text.remove_prefix(tokenStart);

		const size_t tokenEnd = std::min(text.find_first_of(" \t"), text.size());
		const auto token = text.substr(0, tokenEnd);

		text.remove_prefix(tokenEnd);

		if (token == "?" || token == "??")
		{
			pattern.bytes.push_back(0);
			pattern.known.push_back(false);
			continue;
		}

		uint8_t value = 0;
		const auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), value, 16);

		if (token.size() > 2 || error != std::errc() || end != token.data() + token.size())
			return std::nullopt;

		pattern.bytes.push_back(value);
		pattern.known.push_back(true);
	}

	if (pattern.bytes.empty())
		return std::nullopt;

	return pattern;
}

std::string BytePattern::ToString() const
{
	std::string text;

	for (size_t index = 0; index < bytes.size(); index++)
	{
		if (index > 0)
			text += ' ';

		text += known[index] ? std::format("{:02X}", bytes[index]) : "?";
	}

	return text;
}

bool BytePattern::Matches(const uint8_t* data) const
{
	for (size_t index = 0; index < bytes.size(); index++)
	{
		if (known[index] && data[index] != bytes[index])
			return false;
	}

	return true;
}
