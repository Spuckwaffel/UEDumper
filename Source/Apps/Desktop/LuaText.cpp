#include "Apps/Desktop/LuaText.hpp"

#include "Core/Base/TextHelpers.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>
#include <unordered_set>

namespace
{
	const std::unordered_set<std::string_view> keywords{
		"and",
		"break",
		"do",
		"else",
		"elseif",
		"end",
		"false",
		"for",
		"function",
		"goto",
		"if",
		"in",
		"local",
		"nil",
		"not",
		"or",
		"repeat",
		"return",
		"then",
		"true",
		"until",
		"while",
	};

	class Highlighter
	{
	public:
		explicit Highlighter(const std::string_view source) : source(source) { lines.emplace_back(); }

		[[nodiscard]] std::vector<std::vector<LuaText::Token>> Run()
		{
			while (position < source.size())
				ReadToken();

			return std::move(lines);
		}

	private:
		void ReadToken()
		{
			const char character = source[position];

			if (source.substr(position, 2) == "--")
			{
				const auto blockEnd = LongBracketEnd(position + 2);

				Emit(blockEnd ? *blockEnd : std::min(source.find('\n', position), source.size()), "cm");
				return;
			}

			if (const auto blockEnd = LongBracketEnd(position))
			{
				Emit(*blockEnd, "st");
				return;
			}

			if (character == '"' || character == '\'')
			{
				Emit(StringEnd(), "st");
				return;
			}

			if (std::isdigit(static_cast<unsigned char>(character)))
			{
				Emit(EndOf(position, [](const char next) { return TextHelpers::IsIdentifierCharacter(next) || next == '.'; }), "nu");
				return;
			}

			if (TextHelpers::IsIdentifierCharacter(character))
			{
				const size_t end = EndOf(position, &TextHelpers::IsIdentifierCharacter);
				const auto word = source.substr(position, end - position);
				const bool isCall = end < source.size() && source[end] == '(';

				Emit(end, keywords.contains(word) ? "kw" : isCall ? "fn" : "plain");
				return;
			}

			Emit(position + 1, "plain");
		}

		template <typename Matches>
		[[nodiscard]] size_t EndOf(size_t end, const Matches& matches) const
		{
			while (end < source.size() && matches(source[end]))
				end++;

			return end;
		}

		[[nodiscard]] size_t StringEnd() const
		{
			const char quote = source[position];
			size_t end = position + 1;

			while (end < source.size() && source[end] != quote && source[end] != '\n')
				end += source[end] == '\\' ? 2 : 1;

			return std::min(end < source.size() && source[end] == quote ? end + 1 : end, source.size());
		}

		[[nodiscard]] std::optional<size_t> LongBracketEnd(const size_t start) const
		{
			if (start >= source.size() || source[start] != '[')
				return std::nullopt;

			const size_t second = EndOf(start + 1, [](const char next) { return next == '='; });

			if (second >= source.size() || source[second] != '[')
				return std::nullopt;

			const auto closing = "]" + std::string(second - start - 1, '=') + "]";
			const size_t found = source.find(closing, second);

			return found == std::string_view::npos ? source.size() : found + closing.size();
		}

		void Emit(const size_t end, const char* style)
		{
			while (position < end)
			{
				const size_t lineEnd = std::min(source.find('\n', position), end);

				if (lineEnd > position)
					Append(source.substr(position, lineEnd - position), style);

				position = lineEnd;

				if (position < end)
				{
					lines.emplace_back();
					position++;
				}
			}
		}

		void Append(const std::string_view text, const std::string_view style)
		{
			auto& line = lines.back();

			if (!line.empty() && line.back().style == style)
				line.back().text += text;
			else
				line.push_back({ std::string(text), std::string(style) });
		}

		std::string_view source;
		size_t position = 0;
		std::vector<std::vector<LuaText::Token>> lines;
	};
}

std::vector<std::vector<LuaText::Token>> LuaText::Highlight(const std::string_view source)
{
	return Highlighter(source).Run();
}
