#pragma once

#include "Core/Reflection/Database.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Workspace
{
	struct Member
	{
		uint32_t offset = 0;
		int bit = -1;
		std::string type;
		std::string name;
		uint32_t size = 0;
		bool missed = false;
		bool edited = false;
	};

	struct Struct
	{
		bool isClass = false;
		std::string name;
		std::string superName;
		uint32_t size = 0;
		int index = 0;
		uint64_t address = 0;
		std::string fullName;
		std::vector<Member> members;
	};

	struct EnumItem
	{
		std::string name;
		int64_t value = 0;
	};

	struct Enum
	{
		std::string name;
		std::string type;
		int index = 0;
		uint64_t address = 0;
		std::string fullName;
		std::vector<EnumItem> items;
	};

	struct Parameter
	{
		std::string type;
		std::string name;
		bool out = false;
	};

	struct Function
	{
		std::string key;
		std::string owner;
		std::string name;
		std::string returnType;
		std::vector<std::string> flags;
		std::vector<Parameter> params;
		int index = 0;
		uint64_t address = 0;
		uint64_t binaryOffset = 0;
		std::string customExecClass;
		uint64_t customExecOffset = 0;
		std::string fullName;
	};

	struct Package
	{
		std::string name;
		std::vector<Struct> classes;
		std::vector<Struct> structs;
		std::vector<Enum> enums;
		std::vector<Function> functions;

		[[nodiscard]] size_t ItemCount() const { return classes.size() + structs.size() + enums.size() + functions.size(); }
	};

	struct TypeToken
	{
		std::string text;
		std::string style;
	};

	void Populate(const Reflection::Database& database);

	void Clear();

	const std::vector<Package>& Packages();

	const Package* FindPackage(std::string_view name);

	const Struct* FindStruct(std::string_view name);

	const Enum* FindEnum(std::string_view name);

	const Function* FindFunction(std::string_view key);

	const Package* PackageOf(std::string_view objectName);

	bool HasObject(std::string_view name);

	size_t ObjectCount();

	std::vector<const Struct*> SuperChain(const Struct& structEntry);

	uint32_t InheritedSize(const Struct& structEntry);

	std::string MemberKind(const Member& member);

	std::vector<TypeToken> TypeTokens(const std::string& type);

	std::string Hex(uint64_t value, int width = 4);

	std::string ShortHex(uint64_t value);

	std::string FormatCount(int64_t value);
}
