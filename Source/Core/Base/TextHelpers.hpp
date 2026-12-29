#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace TextHelpers
{
	[[nodiscard]] inline std::string Lowercase(std::string text)
	{
		std::ranges::transform(text, text.begin(), [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });

		return text;
	}

	[[nodiscard]] inline bool EqualsIgnoreCase(const std::string_view left, const std::string_view right)
	{
		return std::ranges::equal(left, right, [](const unsigned char leftCharacter, const unsigned char rightCharacter) { return std::tolower(leftCharacter) == std::tolower(rightCharacter); });
	}

	[[nodiscard]] inline bool ContainsIgnoreCase(const std::string_view text, const std::string_view part)
	{
		const auto match = std::ranges::search(text, part, [](const unsigned char textCharacter, const unsigned char partCharacter) { return std::tolower(textCharacter) == std::tolower(partCharacter); });

		return !match.empty();
	}

	[[nodiscard]] inline bool IsIdentifierCharacter(const char character)
	{
		return std::isalnum(static_cast<unsigned char>(character)) || character == '_';
	}

	[[nodiscard]] inline std::string JoinNames(const std::vector<std::string>& names)
	{
		std::string joined;

		for (const auto& name : names)
			joined += (joined.empty() ? "" : ", ") + name;

		return joined;
	}

	[[nodiscard]] inline std::string OffsetText(const std::string_view module, const uint64_t rva)
	{
		return module.empty() ? std::format("0x{:X}", rva) : std::format("{}+0x{:X}", module, rva);
	}

	inline void AppendUtf8(std::string& text, const uint32_t codePoint)
	{
		if (codePoint < 0x80)
		{
			text += static_cast<char>(codePoint);
		}
		else if (codePoint < 0x800)
		{
			text += static_cast<char>(0xC0 | (codePoint >> 6));
			text += static_cast<char>(0x80 | (codePoint & 0x3F));
		}
		else if (codePoint < 0x10000)
		{
			text += static_cast<char>(0xE0 | (codePoint >> 12));
			text += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
			text += static_cast<char>(0x80 | (codePoint & 0x3F));
		}
		else
		{
			text += static_cast<char>(0xF0 | (codePoint >> 18));
			text += static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F));
			text += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
			text += static_cast<char>(0x80 | (codePoint & 0x3F));
		}
	}

	[[nodiscard]] inline std::string Utf16ToUtf8(const std::u16string_view wideText)
	{
		std::string text;
		text.reserve(wideText.size());

		for (size_t index = 0; index < wideText.size(); index++)
		{
			uint32_t codePoint = wideText[index];

			const bool isHighSurrogate = codePoint >= 0xD800 && codePoint <= 0xDBFF;

			if (isHighSurrogate && index + 1 < wideText.size())
			{
				const uint32_t lowSurrogate = wideText[index + 1];

				if (lowSurrogate >= 0xDC00 && lowSurrogate <= 0xDFFF)
				{
					codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (lowSurrogate - 0xDC00);
					index++;
				}
			}

			AppendUtf8(text, codePoint);
		}

		return text;
	}
}
