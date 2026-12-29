#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct BytePattern
{
	std::vector<uint8_t> bytes;
	std::vector<bool> known;

	static std::optional<BytePattern> Parse(std::string_view text);

	[[nodiscard]] std::string ToString() const;

	[[nodiscard]] bool Matches(const uint8_t* data) const;

	[[nodiscard]] size_t Size() const { return bytes.size(); }
};
