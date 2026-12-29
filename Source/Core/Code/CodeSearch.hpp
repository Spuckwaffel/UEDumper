#pragma once

#include "Core/System/PatternScanner.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class CodeSearch
{
public:
	struct GameString
	{
		uint64_t address = 0;
		std::string text;
		bool wide = false;
	};

	struct Instruction
	{
		uint64_t address = 0;
		std::string bytes;
		std::string text;
		std::optional<uint64_t> target;
	};

	enum class ReferenceKind
	{
		Code,
		Data,
	};

	struct Reference
	{
		ReferenceKind kind = ReferenceKind::Code;
		uint64_t address = 0;
		uint64_t target = 0;
		std::optional<uint64_t> function;
		std::string text;
	};

	struct Function
	{
		uint64_t start = 0;
		uint64_t end = 0;
	};

	explicit CodeSearch(const Process& process);

	[[nodiscard]] std::vector<GameString> FindStrings(std::string_view part, size_t limit) const;

	[[nodiscard]] std::vector<Reference> FindReferences(std::vector<uint64_t> targets, size_t limit) const;

	[[nodiscard]] std::expected<std::vector<Instruction>, std::string> Disassemble(uint64_t address, size_t count) const;

	[[nodiscard]] std::optional<Function> FunctionAt(uint64_t address) const;

	[[nodiscard]] std::optional<GameString> StringAt(uint64_t address) const;

private:
	struct DataRegion
	{
		uint64_t start = 0;
		uint64_t size = 0;
	};

	void VisitData(const std::function<bool(uint64_t start, const std::vector<uint8_t>& bytes, size_t searched)>& visit) const;

	[[nodiscard]] std::optional<Reference> VerifyX86(uint64_t operandAddress, uint64_t target) const;

	void FindX86References(const PatternScanner::CodeRegion& region, const std::vector<uint64_t>& targets, size_t limit, std::vector<Reference>& references) const;

	void FindArm64References(const PatternScanner::CodeRegion& region, const std::vector<uint64_t>& targets, size_t limit, std::vector<Reference>& references) const;

	void FindDataReferences(const std::vector<uint64_t>& targets, size_t limit, std::vector<Reference>& references) const;

	const Process& process;
	PatternScanner scanner;
	std::vector<PatternScanner::FunctionRange> functions;
	std::vector<DataRegion> dataRegions;
	size_t pointerSize = 8;
};
