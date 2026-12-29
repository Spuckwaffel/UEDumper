#pragma once

#include "Core/System/BytePattern.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <optional>
#include <vector>

class PatternScanner
{
public:
	struct CodeRegion
	{
		uint64_t start = 0;
		std::vector<uint8_t> bytes;
	};

	struct FunctionRange
	{
		uint64_t start = 0;
		uint64_t end = 0;
		uint64_t unwindInfo = 0;
	};

	explicit PatternScanner(const Process& process);

	PatternScanner(const Process& process, const Module& module);

	[[nodiscard]] std::optional<uint64_t> Find(const BytePattern& pattern) const;

	[[nodiscard]] std::vector<uint64_t> FindAll(const BytePattern& pattern) const;

	[[nodiscard]] std::optional<uint64_t> FollowRelative(uint64_t instruction, int displacementOffset, int instructionSize) const;

	[[nodiscard]] const std::vector<CodeRegion>& CodeRegions() const { return codeRegions; }

	[[nodiscard]] std::vector<FunctionRange> ReadFunctionRanges() const;

private:
	void ReadPeCodeRegions(uint64_t imageBase);

	void ReadElfCodeRegions(uint64_t imageBase);

	[[nodiscard]] std::vector<FunctionRange> ReadElfFunctionRanges(uint64_t imageBase) const;

	const Process& process;
	uint64_t imageBase = 0;
	uint64_t imageSize = 0;
	std::vector<CodeRegion> codeRegions;
};
