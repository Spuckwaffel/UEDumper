#include "Script/Export/DecryptionExporter.hpp"

#include "Core/Base/Logger.hpp"
#include "Core/Engine/Decryption.hpp"
#include "Core/Layout/MemberOffsets.hpp"
#include "Core/Lua/DecryptionTranslator.hpp"
#include "Script/DecryptionScript.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>

namespace DecryptionExporter
{
	namespace
	{
		using DecryptionTranslator::Hook;
		using DecryptionTranslator::Type;

		std::vector<std::string> MemberHookNames(MemberOffsets offsets)
		{
			std::vector<std::string> names;

			offsets.ForEach([&names](const std::string_view className, const std::string_view memberName, int&) { names.push_back(std::format("{}.{}", className, memberName)); });

			names.insert(names.end(), Decryption::objectHookNames.begin(), Decryption::objectHookNames.end());

			return names;
		}

		std::expected<std::optional<Hook>, std::string> DescribeHook(const std::string& hookName, const std::vector<std::string>& scriptHooks, const std::vector<std::string>& memberHookNames)
		{
			constexpr std::array<std::string_view, 6> nameHookNames{ "GNames.Block", "GNames.Entry", "GNames.EntryAddress", "FName.Header", Decryption::characterHookName, Decryption::nameEntryHook };

			if (hookName == Decryption::resolveHookName)
			{
				if (std::ranges::none_of(scriptHooks, [&nameHookNames](const std::string& name) { return std::ranges::contains(nameHookNames, name); }))
					return std::unexpected(std::format("{} can't be translated; decrypt names with Decrypt[\"{}\"] = function(bytes, index)", hookName, Decryption::nameEntryHook));

				Logger::Log(LogLevel::Warning, "DECRYPTION", "%s can't be translated and is left out; the generated code reads names with the other name hooks", hookName.c_str());

				return std::nullopt;
			}

			Hook hook{ .functionName = DecryptionWriter::HookFunctionName(hookName) };

			if (hookName == Decryption::characterHookName)
			{
				hook.parameterNames = { "character", "position", "length", "wide" };
				hook.parameterTypes = { Type::Integer, Type::Integer, Type::Integer, Type::Boolean };
			}
			else if (hookName == Decryption::nameEntryHook)
			{
				hook.parameterNames = { "bytes", "index" };
				hook.parameterTypes = { Type::Text, Type::Integer };
				hook.returnType = Type::Text;
			}
			else if (!std::ranges::contains(Decryption::pointNames, hookName) && !std::ranges::contains(memberHookNames, hookName))
			{
				if (!Decryption::IsMemberPathSyntax(hookName))
					return std::unexpected(std::format("unknown hook {}", hookName));

				hook.isField = true;
			}

			return hook;
		}
	}

	std::expected<DecryptionWriter::DecryptionCode, std::string> Translate(const std::string_view source, const std::vector<std::string>& memberHookNames, const Language language)
	{
		const auto describeHook = [&memberHookNames](const std::string& hookName, const std::vector<std::string>& scriptHooks) { return DescribeHook(hookName, scriptHooks, memberHookNames); };

		return DecryptionTranslator::Translate(source, { .describeHook = describeHook, .language = Languages::Get(language).decryption });
	}

	std::expected<DecryptionWriter::DecryptionCode, std::string> TranslateForConfig(const EngineConfig& config, const std::filesystem::path& configDirectory, const Language language)
	{
		if (config.decryptionScript.empty())
			return DecryptionWriter::DecryptionCode{};

		const auto scriptPath = DecryptionScript::ResolvePath(config.decryptionScript, configDirectory);

		std::ifstream file(scriptPath, std::ios::binary);
		if (!file)
			return std::unexpected(std::format("The decryption script {} can't be opened", scriptPath.string()));

		const std::string source((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

		auto offsets = MemberOffsets::Compute(config);
		offsets.ApplyOverrides(config.memberOffsetOverrides);

		auto code = Translate(source, MemberHookNames(offsets), language);

		if (!code)
			return std::unexpected(std::format("{} can't be translated: {}", scriptPath.string(), code.error()));

		return code;
	}
}
