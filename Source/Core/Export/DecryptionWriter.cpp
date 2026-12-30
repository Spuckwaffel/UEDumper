#include "Core/Export/DecryptionWriter.hpp"

#include "Core/Base/Logger.hpp"
#include "Core/Engine/Decryption.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <set>
#include <system_error>
#include <tuple>

namespace DecryptionWriter
{
	namespace
	{
		constexpr std::string_view RuntimeMembers[] = { "UObject.ClassPrivate", "UObject.OuterPrivate", "UObject.NamePrivate", "UStruct.SuperStruct" };

		constexpr std::string_view NameMembers[] = { "UObject.NamePrivate", "FField.NamePrivate", "FFieldClass.Name" };

		void WriteValueFunction(std::ostream& stream, const std::string& apiName, const std::string& body)
		{
			stream << std::format("\n\tinline uint64_t {}([[maybe_unused]] const uint64_t value, [[maybe_unused]] const uint64_t address)\n\t{{\n\t\treturn {};\n\t}}\n", apiName, body);
		}

	}

	std::string ApiName(const std::string_view hookName)
	{
		std::string name(hookName);
		std::erase(name, '.');

		return name;
	}

	std::string HookFunctionName(const std::string_view hookName)
	{
		return "Decrypt" + ApiName(hookName);
	}

	Plan Describe(const MemberOffsets& offsets, const DecryptionCode& decryption)
	{
		const auto hookFunction = [&decryption](const std::string_view hookName) { return std::ranges::contains(decryption.hooks, hookName) ? HookFunctionName(hookName) : std::string(); };

		Plan plan;
		plan.characterFunction = hookFunction(Decryption::characterHookName);
		plan.entryFunction = hookFunction(Decryption::nameEntryHook);
		plan.resolveFunction = hookFunction(Decryption::resolveHookName);
		plan.hasItemAddressHook = !hookFunction("GObjects.ItemAddress").empty();

		for (const auto pointName : Decryption::pointNames)
			plan.points.push_back({ ApiName(pointName), hookFunction(pointName) });

		const std::tuple<std::string_view, int, int> nameFields[] = {
			{ "FName.ComparisonIndex", offsets.name.comparisonIndex, offsets.name.comparisonIndex },
			{ "FName.Number", offsets.name.number, offsets.name.DecodedNumberOffset() },
			{ "FName.DisplayIndex", offsets.name.displayIndex, offsets.name.displayIndex },
		};

		for (const auto& [fieldName, fieldOffset, decodedOffset] : nameFields)
		{
			const auto function = hookFunction(fieldName);

			if (function.empty() || fieldOffset < 0)
				continue;

			if (fieldOffset + 4 > 8 || decodedOffset + 4 > 8)
			{
				Logger::Log(LogLevel::Warning, "MDK GEN", "%s is outside the first 8 bytes of FName and isn't decrypted in the MDK", std::string(fieldName).c_str());
				continue;
			}

			plan.nameFields.push_back({ ApiName(fieldName), function, fieldOffset, decodedOffset });
		}

		std::set<std::string> memberNames(std::begin(RuntimeMembers), std::end(RuntimeMembers));

		for (const auto& hook : decryption.hooks)
		{
			if (!hook.starts_with("FName.") && !std::ranges::contains(Decryption::pointNames, hook) && hook != Decryption::resolveHookName)
				memberNames.insert(hook);
		}

		for (const auto& member : memberNames)
			plan.members.push_back({ ApiName(member), hookFunction(member), std::ranges::contains(NameMembers, member) });

		return plan;
	}

	bool Write(const std::filesystem::path& path, const Target& target, const MemberOffsets& offsets, const DecryptionCode& decryption)
	{
		std::error_code errorCode;
		std::filesystem::create_directories(path.parent_path(), errorCode);

		std::ofstream stream(path);
		if (!stream)
		{
			Logger::Log(LogLevel::Error, "DECRYPTION", "Failed to open %s", path.string().c_str());
			return false;
		}

		const auto plan = Describe(offsets, decryption);

		stream << "#pragma once\n\n";
		stream << target.includes;
		stream << DecryptionTranslator::HelperIncludes() << "\n";

		stream << "namespace " << target.namespaceName << "\n{\n" << target.memoryAccess << DecryptionTranslator::HelperFunctions() << "}\n\n";

		if (!decryption.source.empty())
			stream << "namespace " << target.namespaceName << "::Script\n{\n" << decryption.source << "}\n\n";

		stream << "namespace " << target.namespaceName << "\n{\n";
		stream << std::format("\tconstexpr bool hasCharacterHook = {};\n", !plan.characterFunction.empty());
		stream << std::format("\tconstexpr bool hasItemAddressHook = {};\n", plan.hasItemAddressHook);
		stream << std::format("\tconstexpr bool hasResolveHook = {};\n\n", !plan.resolveFunction.empty());

		stream << "\tinline void Initialize()\n\t{\n";
		if (!decryption.source.empty())
			stream << "\t\tstatic const bool initialized = []()\n\t\t{\n\t\t\tScript::InitializeScript();\n\t\t\treturn true;\n\t\t}();\n\n\t\t(void)initialized;\n";
		stream << "\t}\n";

		for (const auto& point : plan.points)
			WriteValueFunction(stream, point.name, point.hookFunction.empty() ? "value" : std::format("Script::{}(value, address)", point.hookFunction));

		stream << "\n\tinline uint64_t FNameCharacter([[maybe_unused]] const uint64_t character, [[maybe_unused]] const uint64_t position, [[maybe_unused]] const uint64_t length, [[maybe_unused]] const bool wide)\n\t{\n";
		stream << (!plan.characterFunction.empty() ? std::format("\t\treturn Script::{}(character, position, length, wide);\n", plan.characterFunction) : "\t\treturn character;\n");
		stream << "\t}\n";

		stream << "\n\tinline std::string FNameEntry(std::string bytes, [[maybe_unused]] const uint64_t index)\n\t{\n";
		stream << (!plan.entryFunction.empty() ? std::format("\t\treturn Script::{}(std::move(bytes), index);\n", plan.entryFunction) : "\t\treturn bytes;\n");
		stream << "\t}\n";

		stream << "\n\tinline std::string GNamesResolve([[maybe_unused]] const uint64_t index)\n\t{\n";
		stream << (!plan.resolveFunction.empty() ? std::format("\t\treturn Script::{}(index);\n", plan.resolveFunction) : "\t\treturn {};\n");
		stream << "\t}\n";

		std::string fieldCode;

		for (const auto& field : plan.nameFields)
		{
			fieldCode += "\n";
			fieldCode += std::format("\t\tconst uint64_t {0}Field = Script::{1}((value >> {2}) & 0xFFFFFFFF, address + {3}) & 0xFFFFFFFF;\n", field.name, field.hookFunction, field.offset * 8, field.offset);
			fieldCode += std::format("\t\trecord = (record & ~(0xFFFFFFFFull << {0})) | ({1}Field << {0});\n", field.decodedOffset * 8, field.name);
		}

		if (fieldCode.empty())
			WriteValueFunction(stream, "FNameRecord", "value");
		else
			stream << "\n\tinline uint64_t FNameRecord(const uint64_t value, const uint64_t address)\n\t{\n\t\tuint64_t record = value;\n" << fieldCode << "\n\t\treturn record;\n\t}\n";

		for (const auto& member : plan.members)
		{
			std::string body = member.hookFunction.empty() ? "value" : std::format("Script::{}(value, address)", member.hookFunction);

			if (member.isName)
				body = std::format("FNameRecord({}, address)", body);

			WriteValueFunction(stream, member.name, body);
		}

		stream << "}\n";

		return true;
	}
}
