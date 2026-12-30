#pragma once

#include "Core/Layout/MemberOffsets.hpp"
#include "Core/Lua/DecryptionTranslator.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace DecryptionWriter
{
	using DecryptionCode = DecryptionTranslator::Code;

	struct Target
	{
		std::string namespaceName;
		std::string includes;
		std::string memoryAccess;
	};

	struct Wrapper
	{
		std::string name;
		std::string hookFunction;
		bool isName = false;
	};

	struct NameField
	{
		std::string name;
		std::string hookFunction;
		int offset = 0;
		int decodedOffset = 0;
	};

	struct Plan
	{
		std::string characterFunction;
		std::string entryFunction;
		std::string resolveFunction;
		bool hasItemAddressHook = false;
		std::vector<Wrapper> points;
		std::vector<NameField> nameFields;
		std::vector<Wrapper> members;
	};

	[[nodiscard]] std::string ApiName(std::string_view hookName);

	[[nodiscard]] std::string HookFunctionName(std::string_view hookName);

	[[nodiscard]] Plan Describe(const MemberOffsets& offsets, const DecryptionCode& decryption);

	bool Write(const std::filesystem::path& path, const Target& target, const MemberOffsets& offsets, const DecryptionCode& decryption);
}
