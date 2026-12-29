#include "Core/System/PatternScanner.hpp"

#include "Core/Base/Logger.hpp"

#include <algorithm>
#include <cstring>
#include <functional>
#include <string_view>
#include <utility>

namespace
{
	std::pair<size_t, size_t> LongestKnownRun(const BytePattern& pattern)
	{
		size_t bestStart = 0;
		size_t bestLength = 0;
		size_t runStart = 0;

		for (size_t index = 0; index <= pattern.Size(); index++)
		{
			if (index < pattern.Size() && pattern.known[index])
				continue;

			if (index - runStart > bestLength)
			{
				bestStart = runStart;
				bestLength = index - runStart;
			}

			runStart = index + 1;
		}

		return { bestStart, bestLength };
	}

	struct DosHeader
	{
		uint16_t magic;
		uint8_t unused[58];
		int32_t newHeaderOffset;
	};

	struct PeFileHeader
	{
		uint16_t machine;
		uint16_t numberOfSections;
		uint32_t timeDateStamp;
		uint32_t pointerToSymbolTable;
		uint32_t numberOfSymbols;
		uint16_t sizeOfOptionalHeader;
		uint16_t characteristics;
	};

	struct PeSectionHeader
	{
		char name[8];
		uint32_t virtualSize;
		uint32_t virtualAddress;
		uint32_t sizeOfRawData;
		uint32_t pointerToRawData;
		uint32_t pointerToRelocations;
		uint32_t pointerToLinenumbers;
		uint16_t numberOfRelocations;
		uint16_t numberOfLinenumbers;
		uint32_t characteristics;
	};

	struct ElfHeader
	{
		uint8_t identification[16];
		uint16_t type;
		uint16_t machine;
		uint32_t version;
		uint64_t entry;
		uint64_t programHeaderOffset;
		uint64_t sectionHeaderOffset;
		uint32_t flags;
		uint16_t headerSize;
		uint16_t programHeaderEntrySize;
		uint16_t programHeaderCount;
		uint16_t sectionHeaderEntrySize;
		uint16_t sectionHeaderCount;
		uint16_t sectionNameIndex;
	};

	struct ElfProgramHeader
	{
		uint32_t type;
		uint32_t flags;
		uint64_t offset;
		uint64_t virtualAddress;
		uint64_t physicalAddress;
		uint64_t fileSize;
		uint64_t memorySize;
		uint64_t alignment;
	};

	struct ElfUnwindHeader
	{
		uint8_t version;
		uint8_t framePointerEncoding;
		uint8_t functionCountEncoding;
		uint8_t tableEncoding;
		int32_t framePointer;
		uint32_t functionCount;
	};

	struct ElfUnwindEntry
	{
		int32_t functionStart;
		int32_t frameEntry;
	};

	static_assert(sizeof(DosHeader) == 64);
	static_assert(sizeof(PeFileHeader) == 20);
	static_assert(sizeof(PeSectionHeader) == 40);
	static_assert(sizeof(ElfHeader) == 64);
	static_assert(sizeof(ElfProgramHeader) == 56);
	static_assert(sizeof(ElfUnwindHeader) == 12);
	static_assert(sizeof(ElfUnwindEntry) == 8);

	constexpr uint16_t dosSignature = 0x5A4D;
	constexpr uint32_t ntSignature = 0x00004550;
	constexpr uint32_t elfSignature = 0x464C457F;
	constexpr uint32_t elfLoadableSegment = 1;
	constexpr uint32_t elfExecutableFlag = 1;
	constexpr uint32_t elfUnwindSegment = 0x6474E550;
	constexpr uint32_t peExecutableSection = 0x20000000;

	constexpr uint8_t unwindHeaderVersion = 1;
	constexpr uint8_t relativeSigned4Encoding = 0x1B;
	constexpr uint8_t unsigned4Encoding = 0x03;
	constexpr uint8_t headerRelativeSigned4Encoding = 0x3B;

	struct PeRuntimeFunction
	{
		uint32_t beginAddress;
		uint32_t endAddress;
		uint32_t unwindData;
	};

	static_assert(sizeof(PeRuntimeFunction) == 12);

	std::vector<PeSectionHeader> ReadPeSections(const Process& process, const uint64_t imageBase)
	{
		const auto dosHeader = process.Read<DosHeader>(imageBase);
		const uint64_t ntHeaderAddress = imageBase + dosHeader.newHeaderOffset;

		if (dosHeader.magic != dosSignature || process.Read<uint32_t>(ntHeaderAddress) != ntSignature)
			return {};

		const auto fileHeader = process.Read<PeFileHeader>(ntHeaderAddress + sizeof(uint32_t));
		const uint64_t sectionTable = ntHeaderAddress + sizeof(uint32_t) + sizeof(PeFileHeader) + fileHeader.sizeOfOptionalHeader;

		std::vector<PeSectionHeader> sections(fileHeader.numberOfSections);
		process.Read(sectionTable, sections.data(), sections.size() * sizeof(PeSectionHeader));

		return sections;
	}

	struct PeDataDirectory
	{
		uint32_t virtualAddress;
		uint32_t size;
	};

	static_assert(sizeof(PeDataDirectory) == 8);

	constexpr uint64_t peDataDirectoriesOffset = 112;
	constexpr uint32_t peExceptionDirectory = 3;

	PeDataDirectory ReadPeExceptionDirectory(const Process& process, const uint64_t imageBase)
	{
		const auto dosHeader = process.Read<DosHeader>(imageBase);
		const uint64_t ntHeaderAddress = imageBase + dosHeader.newHeaderOffset;

		if (dosHeader.magic != dosSignature || process.Read<uint32_t>(ntHeaderAddress) != ntSignature)
			return {};

		const uint64_t optionalHeader = ntHeaderAddress + sizeof(uint32_t) + sizeof(PeFileHeader);

		return process.Read<PeDataDirectory>(optionalHeader + peDataDirectoriesOffset + peExceptionDirectory * sizeof(PeDataDirectory));
	}

	std::string_view SectionName(const PeSectionHeader& section)
	{
		return std::string_view(section.name, strnlen(section.name, sizeof(section.name)));
	}

	struct ElfLayout
	{
		std::vector<ElfProgramHeader> programHeaders;
		uint64_t firstLoadAddress = UINT64_MAX;
	};

	ElfLayout ReadElfLayout(const Process& process, const uint64_t imageBase)
	{
		const auto header = process.Read<ElfHeader>(imageBase);

		ElfLayout layout{ std::vector<ElfProgramHeader>(header.programHeaderCount) };
		process.Read(imageBase + header.programHeaderOffset, layout.programHeaders.data(), layout.programHeaders.size() * sizeof(ElfProgramHeader));

		for (const auto& programHeader : layout.programHeaders)
		{
			if (programHeader.type == elfLoadableSegment)
				layout.firstLoadAddress = std::min(layout.firstLoadAddress, programHeader.virtualAddress & ~uint64_t{ 0xFFF });
		}

		return layout;
	}
}

PatternScanner::PatternScanner(const Process& process) : PatternScanner(process, process.MainModule()) {}

PatternScanner::PatternScanner(const Process& process, const Module& module) : process(process), imageBase(module.baseAddress), imageSize(module.size)
{
	const auto signature = process.Read<uint32_t>(imageBase);

	if ((signature & 0xFFFF) == dosSignature)
		ReadPeCodeRegions(imageBase);
	else if (signature == elfSignature)
		ReadElfCodeRegions(imageBase);
	else
		Logger::Log(LogLevel::Error, "SCANNER", "The module at 0x%llX is neither a PE nor an ELF image", static_cast<unsigned long long>(imageBase));
}

void PatternScanner::ReadPeCodeRegions(const uint64_t imageBase)
{
	const auto sections = ReadPeSections(process, imageBase);

	if (sections.empty())
	{
		Logger::Log(LogLevel::Error, "SCANNER", "The PE image at 0x%llX has no NT signature", static_cast<unsigned long long>(imageBase));
		return;
	}

	const bool hasTextSection = std::ranges::any_of(sections, [](const PeSectionHeader& section) { return SectionName(section) == ".text"; });

	for (const auto& section : sections)
	{
		const bool isCode = hasTextSection ? SectionName(section) == ".text" : (section.characteristics & peExecutableSection) != 0;

		if (!isCode)
			continue;

		CodeRegion region{ imageBase + section.virtualAddress, std::vector<uint8_t>(section.virtualSize) };
		process.Read(region.start, region.bytes.data(), region.bytes.size());

		codeRegions.push_back(std::move(region));
	}
}

void PatternScanner::ReadElfCodeRegions(const uint64_t imageBase)
{
	const auto layout = ReadElfLayout(process, imageBase);

	for (const auto& programHeader : layout.programHeaders)
	{
		if (programHeader.type != elfLoadableSegment || !(programHeader.flags & elfExecutableFlag))
			continue;

		CodeRegion region{
			imageBase + programHeader.virtualAddress - layout.firstLoadAddress,
			std::vector<uint8_t>(programHeader.memorySize),
		};

		process.Read(region.start, region.bytes.data(), region.bytes.size());

		codeRegions.push_back(std::move(region));
	}
}

std::optional<uint64_t> PatternScanner::Find(const BytePattern& pattern) const
{
	for (const auto& region : codeRegions)
	{
		if (region.bytes.size() < pattern.Size())
			continue;

		const size_t lastStart = region.bytes.size() - pattern.Size();

		for (size_t index = 0; index <= lastStart; index++)
		{
			if (pattern.Matches(region.bytes.data() + index))
				return region.start + index;
		}
	}

	return std::nullopt;
}

std::vector<uint64_t> PatternScanner::FindAll(const BytePattern& pattern) const
{
	std::vector<uint64_t> matches;

	const auto [runStart, runLength] = LongestKnownRun(pattern);
	const auto runBegin = pattern.bytes.begin() + static_cast<std::ptrdiff_t>(runStart);
	const std::boyer_moore_horspool_searcher runSearcher(runBegin, runBegin + static_cast<std::ptrdiff_t>(runLength));

	for (const auto& region : codeRegions)
	{
		if (region.bytes.size() < pattern.Size())
			continue;

		const size_t lastStart = region.bytes.size() - pattern.Size();

		if (runLength == 0)
		{
			for (size_t index = 0; index <= lastStart; index++)
				matches.push_back(region.start + index);

			continue;
		}

		const auto regionBegin = region.bytes.begin();
		const auto searchEnd = regionBegin + static_cast<std::ptrdiff_t>(lastStart + runStart + runLength);
		auto searchBegin = regionBegin + static_cast<std::ptrdiff_t>(runStart);

		while (true)
		{
			const auto runFound = std::search(searchBegin, searchEnd, runSearcher);
			if (runFound == searchEnd)
				break;

			const size_t index = static_cast<size_t>(runFound - regionBegin) - runStart;

			if (pattern.Matches(region.bytes.data() + index))
				matches.push_back(region.start + index);

			searchBegin = runFound + 1;
		}
	}

	return matches;
}

std::vector<PatternScanner::FunctionRange> PatternScanner::ReadFunctionRanges() const
{
	if (process.Read<uint32_t>(imageBase) == elfSignature)
		return ReadElfFunctionRanges(imageBase);

	std::vector<FunctionRange> ranges;

	const auto exceptionDirectory = ReadPeExceptionDirectory(process, imageBase);

	std::vector<PeRuntimeFunction> functions(exceptionDirectory.size / sizeof(PeRuntimeFunction));
	process.Read(imageBase + exceptionDirectory.virtualAddress, functions.data(), functions.size() * sizeof(PeRuntimeFunction));

	for (const auto& function : functions)
	{
		if (function.beginAddress < function.endAddress && function.endAddress <= imageSize)
			ranges.push_back({ imageBase + function.beginAddress, imageBase + function.endAddress, imageBase + function.unwindData });
	}

	std::ranges::sort(ranges, {}, &FunctionRange::start);

	return ranges;
}

std::vector<PatternScanner::FunctionRange> PatternScanner::ReadElfFunctionRanges(const uint64_t imageBase) const
{
	const auto layout = ReadElfLayout(process, imageBase);

	const auto unwindSegment = std::ranges::find(layout.programHeaders, elfUnwindSegment, &ElfProgramHeader::type);
	if (unwindSegment == layout.programHeaders.end())
		return {};

	const uint64_t headerAddress = imageBase + unwindSegment->virtualAddress - layout.firstLoadAddress;
	const auto header = process.Read<ElfUnwindHeader>(headerAddress);

	const bool knownEncoding = header.version == unwindHeaderVersion && header.framePointerEncoding == relativeSigned4Encoding && header.functionCountEncoding == unsigned4Encoding && header.tableEncoding == headerRelativeSigned4Encoding;

	if (!knownEncoding)
	{
		Logger::Log(LogLevel::Warning, "SCANNER", "The ELF unwind table has an unknown layout; function bounds fall back to call targets");
		return {};
	}

	std::vector<ElfUnwindEntry> entries(header.functionCount);

	if (!process.Read(headerAddress + sizeof(ElfUnwindHeader), entries.data(), entries.size() * sizeof(ElfUnwindEntry)))
		return {};

	std::vector<uint64_t> starts;
	starts.reserve(entries.size());

	for (const auto& entry : entries)
		starts.push_back(headerAddress + static_cast<int64_t>(entry.functionStart));

	std::ranges::sort(starts);

	const auto duplicates = std::ranges::unique(starts);
	starts.erase(duplicates.begin(), duplicates.end());

	std::vector<FunctionRange> ranges;
	ranges.reserve(starts.size());

	for (const auto& region : codeRegions)
	{
		const uint64_t regionEnd = region.start + region.bytes.size();

		auto start = std::ranges::lower_bound(starts, region.start);

		for (; start != starts.end() && *start < regionEnd; ++start)
		{
			const auto next = std::next(start);
			const uint64_t functionEnd = next != starts.end() && *next < regionEnd ? *next : regionEnd;

			ranges.push_back({ *start, functionEnd });
		}
	}

	return ranges;
}

std::optional<uint64_t> PatternScanner::FollowRelative(const uint64_t instruction, const int displacementOffset, const int instructionSize) const
{
	int32_t displacement = 0;

	if (!process.Read(instruction + displacementOffset, &displacement, sizeof(displacement)))
		return std::nullopt;

	return instruction + instructionSize + displacement;
}
