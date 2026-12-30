#pragma once

#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace DecryptionTranslator
{
	enum class Language
	{
		Cpp,
		Rust,
		CSharp,
		Lua,
	};

	enum class Type
	{
		Integer,
		Boolean,
		Text,
		Table,
		Record,
		Nil,
		Unknown,
	};

	struct Hook
	{
		std::string functionName;
		std::vector<std::string> parameterNames{ "value", "address" };
		std::vector<Type> parameterTypes{ Type::Integer, Type::Integer };
		Type returnType = Type::Integer;
		bool isField = false;
		bool isOptional = false;
	};

	struct Options
	{
		std::function<std::expected<std::optional<Hook>, std::string>(const std::string& hookName, const std::vector<std::string>& scriptHooks)> describeHook;
		int pointerSize = 8;
		Language language = Language::Cpp;
		bool skipsUnused = false;
		bool failuresKeepInput = false;
	};

	struct Code
	{
		std::string source;
		std::vector<std::string> hooks;
		std::vector<std::string> fieldHooks;
		std::vector<std::string> skippedHooks;
	};

	[[nodiscard]] std::string_view HelperIncludes();

	[[nodiscard]] std::string_view HelperFunctions();

	[[nodiscard]] std::string_view HelperFunctions(Language language);

	[[nodiscard]] std::expected<Code, std::string> Translate(std::string_view source, const Options& options);

	[[nodiscard]] std::vector<std::string> HookNames(std::string_view source);
}
