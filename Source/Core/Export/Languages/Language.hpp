#pragma once

#include "Core/Lua/DecryptionTranslator.hpp"

#include <array>
#include <optional>
#include <string>
#include <string_view>

enum class Language
{
	Cpp,
	Rust,
	CSharp,
	Lua,
};

namespace Languages
{
	struct Info
	{
		Language language = Language::Cpp;
		std::string_view key;
		std::string_view name;
		std::string_view folderSuffix;
		DecryptionTranslator::Language decryption = DecryptionTranslator::Language::Cpp;
	};

	inline constexpr std::array<Info, 4> all{ {
		{ Language::Cpp, "cpp", "C++", "", DecryptionTranslator::Language::Cpp },
		{ Language::Rust, "rust", "Rust", "-Rust", DecryptionTranslator::Language::Rust },
		{ Language::CSharp, "csharp", "C#", "-CSharp", DecryptionTranslator::Language::CSharp },
		{ Language::Lua, "lua", "Lua", "-Lua", DecryptionTranslator::Language::Lua },
	} };

	[[nodiscard]] constexpr const Info& Get(const Language language)
	{
		return all[static_cast<size_t>(language)];
	}

	[[nodiscard]] constexpr std::optional<Language> FromKey(const std::string_view key)
	{
		for (const auto& info : all)
		{
			if (info.key == key)
				return info.language;
		}

		return std::nullopt;
	}

	[[nodiscard]] inline std::string FolderName(const std::string_view output, const Language language)
	{
		return std::string(output) + std::string(Get(language).folderSuffix);
	}
}
