#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace EngineName
{
	[[nodiscard]] inline char Fold(const char character)
	{
		return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
	}

	[[nodiscard]] inline bool Equals(const std::string_view left, const std::string_view right)
	{
		return std::ranges::equal(left, right, {}, Fold, Fold);
	}

	[[nodiscard]] inline bool StartsWith(const std::string_view name, const std::string_view prefix)
	{
		return name.size() >= prefix.size() && Equals(name.substr(0, prefix.size()), prefix);
	}

	[[nodiscard]] inline bool EndsWith(const std::string_view name, const std::string_view suffix)
	{
		return name.size() >= suffix.size() && Equals(name.substr(name.size() - suffix.size()), suffix);
	}

	struct Equal
	{
		using is_transparent = void;

		[[nodiscard]] bool operator()(const std::string_view left, const std::string_view right) const { return Equals(left, right); }
	};

	struct Hash
	{
		using is_transparent = void;

		[[nodiscard]] size_t operator()(const std::string_view name) const
		{
			uint64_t hash = 0xCBF29CE484222325;

			for (const char character : name)
				hash = (hash ^ static_cast<uint8_t>(Fold(character))) * 0x100000001B3;

			return static_cast<size_t>(hash);
		}
	};

	template <typename Value>
	using Map = std::unordered_map<std::string, Value, Hash, Equal>;
}
