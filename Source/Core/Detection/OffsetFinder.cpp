#include "Core/Detection/OffsetFinder.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/Detection/NamePoolDetection.hpp"
#include "Core/Detection/ObjectArrayDetection.hpp"
#include "Core/Detection/PointerValidation.hpp"
#include "Core/Dump/DumpProgress.hpp"
#include "Core/Engine/Engine.hpp"
#include "Core/NamePool/NamePool.hpp"
#include "Core/ObjectArray/ObjectArray.hpp"
#include "Core/Objects/UClass.hpp"
#include "Core/System/Arm64Code.hpp"
#include "Core/System/BytePattern.hpp"
#include "Core/System/PatternScanner.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace
{
	constexpr std::array<std::string_view, 11> nameAnchors{
		"ERROR_NAME_SIZE_EXCEEDED",
		"AppendString",
		"FName::AppendString",
		"Default__",
		"ForwardShadingQuality_",
		"AnimBoneCompressionSettings",
		"(BundleName=",
		"InstalledContent",
		"CreateExport",
		"Failed to load Engine class",
		"Failed to load Outer for resource",
	};

	constexpr std::array<std::string_view, 2> worldAnchors{
		"No world was found for object (%s) passed in to UEngine::GetWorldFromContextObject().",
		"r.OneFrameThreadLag",
	};

	constexpr std::array<int, 6> poolBlockOffsets{ 0x00, 0x40, 0x10, 0x08, 0x18, 0x20 };
	constexpr std::array<uint32_t, 9> legacyReachIndices{ 1, 2, 3, 0x4000, 0x8000, 0x10000, 0x20000, 0x40000, 0x80000 };
	constexpr std::array<int, 6> firstObjectNameOffsets{ 0x18, 0x10, 0x1C, 0x20, 0x14, 0x24 };
	constexpr std::array<int, 3> objectNameOffsets{ 0x18, 0x10, 0x24 };
	constexpr std::array<int, 2> objectClassOffsets{ 0x10, 0x08 };

	constexpr int32_t maxObjectCount = 0x4000000;
	constexpr int32_t inlineElementsPerChunk = 0x4000;
	constexpr int inlineCountOffset = 0x1000;
	constexpr int maxPoolBlocks = 0x2000;
	constexpr int standardBlocksOffset = 0x10;
	constexpr int sampledObjectCount = 32;
	constexpr int namedObjectCount = 20;
	constexpr int requiredVtableHits = 16;
	constexpr int minimumIndexedObjects = 16;
	constexpr int nameWalkDepth = 3;
	constexpr size_t nameWalkSize = 0x30;
	constexpr uint64_t anchorWindow = 0x400;
	constexpr uint64_t maximumFunctionSize = 0x10000;
	constexpr int maximumUnwindChain = 8;
	constexpr uint8_t unwindChainFlag = 0x4;
	constexpr uint64_t absoluteAddressLimit = uint64_t{ 1 } << 32;

	constexpr auto immediateSizes = []
	{
		std::array<int8_t, 256> sizes{};
		sizes.fill(-1);

		for (const uint8_t opcode : { 0x03, 0x0B, 0x13, 0x1B, 0x23, 0x2B, 0x33, 0x3B, 0x39, 0x63, 0x85, 0x87, 0x89, 0x8B, 0x8D, 0xFF })
			sizes[opcode] = 0;

		for (const uint8_t opcode : { 0x80, 0x83, 0xC6 })
			sizes[opcode] = 1;

		for (const uint8_t opcode : { 0x81, 0xC7 })
			sizes[opcode] = 4;

		return sizes;
	}();

	constexpr auto twoByteOpcodes = []
	{
		std::array<bool, 256> opcodes{};

		for (const uint8_t opcode : { 0x10, 0x11, 0x28, 0x29, 0xB6, 0xB7, 0xBE, 0xBF })
			opcodes[opcode] = true;

		return opcodes;
	}();

	bool IsRexPrefix(const uint8_t value)
	{
		return (value & 0xF0) == 0x40;
	}

	template <typename Visit>
	void ForEachAddressReference(const PatternScanner::CodeRegion& region, const size_t begin, const size_t end, const bool absoluteAddresses, Visit&& visit)
	{
		const auto& code = region.bytes;
		const size_t limit = std::min(end, code.size());

		for (size_t offset = begin; offset + 6 <= limit; offset++)
		{
			size_t opcodeOffset = offset;
			bool wideOperand = false;

			if (IsRexPrefix(code[offset]))
			{
				wideOperand = code[offset] & 0x08;
				opcodeOffset++;
			}
			else if (offset > 0 && IsRexPrefix(code[offset - 1]))
			{
				continue;
			}

			if (opcodeOffset + 6 > code.size())
				continue;

			if (absoluteAddresses && (code[opcodeOffset] & 0xF8) == 0xB8)
			{
				if (!wideOperand)
				{
					uint32_t immediate = 0;
					std::memcpy(&immediate, code.data() + opcodeOffset + 1, sizeof(immediate));

					visit(region.start + offset, immediate);
				}
				else if (opcodeOffset + 9 <= code.size())
				{
					uint64_t immediate = 0;
					std::memcpy(&immediate, code.data() + opcodeOffset + 1, sizeof(immediate));

					visit(region.start + offset, immediate);
				}

				continue;
			}

			size_t modrmOffset = opcodeOffset + 1;
			int immediateSize = immediateSizes[code[opcodeOffset]];

			if (code[opcodeOffset] == 0x0F)
			{
				if (!twoByteOpcodes[code[opcodeOffset + 1]])
					continue;

				modrmOffset++;
				immediateSize = 0;
			}

			if (immediateSize < 0)
				continue;

			const uint8_t modrm = code[modrmOffset];
			int32_t displacement = 0;

			if ((modrm & 0xC7) == 0x05)
			{
				const size_t instructionEnd = modrmOffset + 5 + static_cast<size_t>(immediateSize);
				if (instructionEnd > code.size())
					continue;

				std::memcpy(&displacement, code.data() + modrmOffset + 1, sizeof(displacement));

				visit(region.start + offset, region.start + instructionEnd + static_cast<int64_t>(displacement));
				continue;
			}

			const bool isAbsoluteOperand = absoluteAddresses && (modrm & 0xC7) == 0x04 && code[modrmOffset + 1] == 0x25;

			if (!isAbsoluteOperand || modrmOffset + 6 + static_cast<size_t>(immediateSize) > code.size())
				continue;

			std::memcpy(&displacement, code.data() + modrmOffset + 2, sizeof(displacement));

			visit(region.start + offset, static_cast<uint64_t>(static_cast<int64_t>(displacement)));
		}
	}

	struct ImageRegion
	{
		uint64_t start = 0;
		std::vector<uint8_t> bytes;
		bool writable = false;

		[[nodiscard]] uint64_t End() const { return start + bytes.size(); }
	};

	class ModuleImage
	{
	public:
		ModuleImage(const Process& process, const Module& module) : process(process), scanner(process, module), base(module.baseAddress), end(base + module.size), absoluteAddresses(end <= absoluteAddressLimit)
		{
			for (const auto& region : process.Regions())
			{
				const uint64_t regionStart = std::max(region.baseAddress, base);
				const uint64_t regionEnd = std::min(region.baseAddress + region.size, end);

				const bool isData = region.protection.size() >= 3 && region.protection[0] == 'r' && region.protection[2] != 'x';

				if (regionStart >= regionEnd || !isData)
					continue;

				ImageRegion data{ regionStart, std::vector<uint8_t>(regionEnd - regionStart), region.protection[1] == 'w' };
				process.Read(data.start, data.bytes.data(), data.bytes.size());

				dataRegions.push_back(std::move(data));
			}

			std::ranges::sort(dataRegions, {}, &ImageRegion::start);

			functions = scanner.ReadFunctionRanges();

			if (functions.empty())
				CollectCallTargets();
		}

		[[nodiscard]] const Process& GetProcess() const { return process; }

		[[nodiscard]] uint64_t Base() const { return base; }

		[[nodiscard]] bool IsInside(const uint64_t address) const { return address >= base && address < end; }

		[[nodiscard]] bool IsHeapPointer(const uint64_t value) const { return PointerValidation::IsPlausiblePointer(value) && !IsInside(value); }

		[[nodiscard]] const std::vector<ImageRegion>& DataRegions() const { return dataRegions; }

		[[nodiscard]] const std::vector<PatternScanner::CodeRegion>& CodeRegions() const { return scanner.CodeRegions(); }

		[[nodiscard]] bool IsData(const uint64_t address) const { return DataRegionAt(address, sizeof(uint64_t)) != nullptr; }

		void Read(const uint64_t address, void* buffer, const size_t size) const
		{
			const auto* region = DataRegionAt(address, size);

			if (region)
				std::memcpy(buffer, region->bytes.data() + (address - region->start), size);
			else
				process.Read(address, buffer, size);
		}

		[[nodiscard]] uint64_t ReadPointer(const uint64_t address) const
		{
			uint64_t value = 0;
			Read(address, &value, sizeof(value));

			return value;
		}

		[[nodiscard]] std::unordered_map<uint64_t, int> CountDataReferences() const
		{
			std::unordered_map<uint64_t, int> references;

			for (const auto& region : scanner.CodeRegions())
			{
				ForEachReference(region, 0, region.bytes.size(), [&](uint64_t, const uint64_t target)
				{
					if ((target & 7) == 0 && IsData(target))
						references[target]++;
				});
			}

			return references;
		}

		[[nodiscard]] std::unordered_set<uint64_t> StringAddresses(const std::string_view text) const
		{
			std::unordered_set<uint64_t> addresses;

			const std::vector<uint8_t> narrowText(text.begin(), text.end());

			std::vector<uint8_t> wideText;

			for (const char character : text)
			{
				wideText.push_back(static_cast<uint8_t>(character));
				wideText.push_back(0);
			}

			for (const auto& bytes : { narrowText, wideText })
			{
				const std::boyer_moore_horspool_searcher searcher(bytes.begin(), bytes.end());

				for (const auto& region : dataRegions)
				{
					for (auto found = std::search(region.bytes.begin(), region.bytes.end(), searcher); found != region.bytes.end(); found = std::search(found + 1, region.bytes.end(), searcher))
						addresses.insert(region.start + static_cast<uint64_t>(found - region.bytes.begin()));
				}
			}

			return addresses;
		}

		[[nodiscard]] std::vector<std::pair<uint64_t, uint64_t>> ReferencesTo(const std::unordered_set<uint64_t>& targets) const
		{
			std::vector<std::pair<uint64_t, uint64_t>> references;

			if (targets.empty())
				return references;

			for (const auto& region : scanner.CodeRegions())
			{
				ForEachReference(region, 0, region.bytes.size(), [&](const uint64_t instruction, const uint64_t target)
				{
					if (targets.contains(target))
						references.emplace_back(instruction, target);
				});
			}

			return references;
		}

		[[nodiscard]] PatternScanner::FunctionRange FunctionContaining(const uint64_t address) const
		{
			if (!functions.empty())
			{
				const auto function = std::ranges::upper_bound(functions, address, {}, &PatternScanner::FunctionRange::start);

				if (function != functions.begin() && address < std::prev(function)->end)
					return *std::prev(function);

				return { address > anchorWindow ? address - anchorWindow : 0, address + anchorWindow };
			}

			const auto next = std::ranges::upper_bound(callTargets, address);

			if (next == callTargets.begin() || address - *std::prev(next) > maximumFunctionSize)
				return { address > anchorWindow ? address - anchorWindow : 0, address + anchorWindow };

			return { *std::prev(next), next != callTargets.end() ? *next : address + anchorWindow };
		}

		[[nodiscard]] uint64_t PrimaryFunction(PatternScanner::FunctionRange function) const
		{
			for (int depth = 0; depth < maximumUnwindChain && function.unwindInfo; depth++)
			{
				std::array<uint8_t, 4> header{};
				Read(function.unwindInfo, header.data(), header.size());

				if (!((header[0] >> 3) & unwindChainFlag))
					break;

				const uint64_t chainedEntry = function.unwindInfo + 4 + ((header[2] + 1ull) & ~1ull) * sizeof(uint16_t);

				std::array<uint32_t, 3> parent{};
				Read(chainedEntry, parent.data(), sizeof(parent));

				if (!parent[0] || parent[0] >= parent[1])
					break;

				function = { base + parent[0], base + parent[1], base + parent[2] };
			}

			return function.start;
		}

		[[nodiscard]] bool IsFunctionStart(const uint64_t address) const
		{
			if (!functions.empty())
			{
				const auto function = std::ranges::lower_bound(functions, address, {}, &PatternScanner::FunctionRange::start);

				return function != functions.end() && function->start == address;
			}

			return std::ranges::binary_search(callTargets, address);
		}

		[[nodiscard]] std::span<const uint8_t> CodeAt(const uint64_t address, const size_t size) const
		{
			for (const auto& region : scanner.CodeRegions())
			{
				if (address < region.start || address >= region.start + region.bytes.size())
					continue;

				const size_t offset = address - region.start;

				return std::span(region.bytes).subspan(offset, std::min(size, region.bytes.size() - offset));
			}

			return {};
		}

		[[nodiscard]] std::unordered_set<uint64_t> AnchorTargets(const std::span<const std::string_view> anchors) const
		{
			std::unordered_set<uint64_t> stringAddresses;

			for (const auto anchor : anchors)
				stringAddresses.merge(StringAddresses(anchor));

			std::unordered_set<uint64_t> targets;

			for (const auto& [reference, stringAddress] : ReferencesTo(stringAddresses))
			{
				const auto function = FunctionContaining(reference);

				targets.merge(ReferencedAddresses(function.start, function.end));
			}

			return targets;
		}

		[[nodiscard]] std::unordered_set<uint64_t> ReferencedAddresses(const uint64_t start, const uint64_t end) const
		{
			std::unordered_set<uint64_t> targets;

			for (const auto& region : scanner.CodeRegions())
			{
				const uint64_t regionEnd = region.start + region.bytes.size();

				if (end <= region.start || start >= regionEnd)
					continue;

				const size_t beginOffset = start > region.start ? start - region.start : 0;
				const size_t endOffset = std::min(end, regionEnd) - region.start;

				ForEachReference(region, beginOffset, endOffset, [&](uint64_t, const uint64_t target) { targets.insert(target); });
			}

			return targets;
		}

	private:
		template <typename Visit>
		void ForEachReference(const PatternScanner::CodeRegion& region, const size_t begin, const size_t end, Visit&& visit) const
		{
			if (!process.IsArm64())
			{
				ForEachAddressReference(region, begin, end, absoluteAddresses, visit);
				return;
			}

			const auto readConstant = [this](const uint64_t address) -> uint64_t
			{
				const auto* data = DataRegionAt(address, sizeof(uint64_t));
				if (!data || data->writable)
					return 0;

				const uint64_t value = ReadPointer(address);

				return IsInside(value) ? value : 0;
			};

			Arm64Code::ForEachAddressReference(region.bytes, region.start, begin, end, readConstant, visit);
		}

		void CollectCallTargets()
		{
			if (process.IsArm64())
			{
				CollectArm64CallTargets();
				return;
			}

			for (const auto& region : scanner.CodeRegions())
			{
				const auto& code = region.bytes;

				for (size_t offset = 0; offset + 5 <= code.size(); offset++)
				{
					if (code[offset] != 0xE8)
						continue;

					int32_t displacement = 0;
					std::memcpy(&displacement, code.data() + offset + 1, sizeof(displacement));

					const auto target = region.start + offset + 5 + static_cast<int64_t>(displacement);

					if ((target & 0xF) == 0 && target >= region.start && target < region.start + code.size())
						callTargets.push_back(target);
				}
			}

			SortCallTargets();
		}

		void CollectArm64CallTargets()
		{
			for (const auto& region : scanner.CodeRegions())
			{
				for (size_t offset = 0; offset + Arm64Code::instructionSize <= region.bytes.size(); offset += Arm64Code::instructionSize)
				{
					const uint32_t instruction = Arm64Code::InstructionAt(region.bytes, offset);

					if (!Arm64Code::IsLinkedBranch(instruction))
						continue;

					const uint64_t target = *Arm64Code::BranchTarget(instruction, region.start + offset);

					if (target >= region.start && target < region.start + region.bytes.size())
						callTargets.push_back(target);
				}
			}

			SortCallTargets();
		}

		void SortCallTargets()
		{
			std::ranges::sort(callTargets);

			const auto duplicates = std::ranges::unique(callTargets);
			callTargets.erase(duplicates.begin(), duplicates.end());
		}

		[[nodiscard]] const ImageRegion* DataRegionAt(const uint64_t address, const size_t size) const
		{
			const auto next = std::ranges::upper_bound(dataRegions, address, {}, &ImageRegion::start);
			if (next == dataRegions.begin())
				return nullptr;

			const auto& region = *std::prev(next);

			return address < region.End() && size <= region.End() - address ? &region : nullptr;
		}

		const Process& process;
		PatternScanner scanner;
		uint64_t base = 0;
		uint64_t end = 0;
		bool absoluteAddresses = false;
		std::vector<ImageRegion> dataRegions;
		std::vector<PatternScanner::FunctionRange> functions;
		std::vector<uint64_t> callTargets;
	};

	void PrefetchPointerChains(const ModuleImage& image, const std::span<const uint64_t> candidates, const std::span<const int> pointerOffsets, const int depth)
	{
		constexpr size_t pointedSize = 0x100;

		const auto& process = image.GetProcess();

		std::vector<uint64_t> pointers;

		for (const auto candidate : candidates)
		{
			for (const int offset : pointerOffsets)
			{
				const uint64_t pointer = image.ReadPointer(candidate + offset);

				if (image.IsHeapPointer(pointer))
					pointers.push_back(pointer);
			}
		}

		for (int level = 0; level < depth && !pointers.empty(); level++)
		{
			process.Prefetch(pointers, pointedSize);

			std::vector<uint64_t> nextPointers;

			for (const auto pointer : pointers)
			{
				const auto next = process.Read<uint64_t>(pointer);

				if (image.IsHeapPointer(next))
					nextPointers.push_back(next);
			}

			pointers = std::move(nextPointers);
		}
	}

	template <typename Visit>
	void ForEachBatch(const std::span<const uint64_t> candidates, Visit&& visit)
	{
		constexpr size_t batchSize = 2048;

		for (size_t first = 0; first < candidates.size() && !DumpProgress::IsCurrentCancelled(); first += batchSize)
		{
			DumpProgress::ReportCount(static_cast<int64_t>(first), static_cast<int64_t>(candidates.size()));

			visit(candidates.subspan(first, std::min(batchSize, candidates.size() - first)));
		}
	}

	void PrefetchObjectArrays(const ModuleImage& image, const std::span<const uint64_t> candidates)
	{
		constexpr std::array objectListOffsets{ 0 };
		constexpr int objectListDepth = 2;

		const auto& process = image.GetProcess();

		PrefetchPointerChains(image, candidates, objectListOffsets, objectListDepth);

		std::vector<uint64_t> firstItems;

		for (const auto candidate : candidates)
		{
			ObjectArrayLayout layout;

			if (const auto items = ObjectArrayDetection::DetectArrayHeader(process, candidate, layout))
				firstItems.push_back(*items);
		}

		process.Prefetch(firstItems, ObjectArrayDetection::itemSampleSize);

		std::vector<uint64_t> objects;

		for (const auto items : firstItems)
			std::ranges::copy(ObjectArrayDetection::ReadItemPointers(process, items), std::back_inserter(objects));

		process.Prefetch(objects, sizeof(uint64_t));
	}

	struct NamePoolCandidate
	{
		uint64_t address = 0;
		NamePoolLayout layout;
		int reach = 0;
		int references = 0;
	};

	std::optional<NamePoolLayout> ProbeNamePool(const Process& process, const uint64_t address)
	{
		NamePoolLayout layout;
		std::vector<int> validatedStrides;

		if (NamePoolDetection::DetectNamePool(process, address, layout, validatedStrides))
			return layout;

		layout = NamePoolLayout{};

		if (NamePoolDetection::DetectLegacyNames(process, address, layout))
			return layout;

		return std::nullopt;
	}

	int MeasureReach(const Process& process, const uint64_t address, const NamePoolLayout& layout)
	{
		if (layout.IsLegacy())
		{
			NamePool names(process, address, layout, false);

			return static_cast<int>(std::ranges::count_if(legacyReachIndices, [&](const uint32_t index) { return names.Resolve(index).size() >= 2; }));
		}

		int blocks = 0;

		while (blocks < maxPoolBlocks && NamePoolDetection::ResolvePoolName(process, address, layout, static_cast<uint32_t>(blocks) << layout.blockBits))
			blocks++;

		return blocks;
	}

	bool MayHoldNamePool(const ModuleImage& image, const uint64_t address)
	{
		return std::ranges::any_of(poolBlockOffsets, [&](const int offset) { return image.IsHeapPointer(image.ReadPointer(address + offset)); });
	}

	class NamePoolCandidates
	{
	public:
		explicit NamePoolCandidates(const ModuleImage& image) : image(image) {}

		void Add(const uint64_t address, const int references)
		{
			const auto existing = candidates.find(address);

			if (existing != candidates.end())
			{
				existing->second.references = std::max(existing->second.references, references);
				return;
			}

			if (rejected.contains(address) || !MayHoldNamePool(image, address))
				return;

			const auto layout = ProbeNamePool(image.GetProcess(), address);

			if (!layout)
			{
				rejected.insert(address);
				return;
			}

			candidates.emplace(address, NamePoolCandidate{ address, *layout, MeasureReach(image.GetProcess(), address, *layout), references });
		}

		void AddWithTarget(const uint64_t address, const int references)
		{
			Add(address, references);

			const auto pointed = image.ReadPointer(address);

			if (pointed != address && image.IsData(pointed))
				Add(pointed, references);
		}

		[[nodiscard]] bool Empty() const { return candidates.empty(); }

		[[nodiscard]] std::vector<NamePoolCandidate> Ranked() const
		{
			std::vector<NamePoolCandidate> ranked;

			for (const auto& [address, candidate] : candidates)
				ranked.push_back(candidate);

			std::ranges::sort(ranked, [](const NamePoolCandidate& left, const NamePoolCandidate& right)
			{
				const bool leftStandard = left.layout.blocksOffset == standardBlocksOffset;
				const bool rightStandard = right.layout.blocksOffset == standardBlocksOffset;

				return std::tie(left.reach, left.references, leftStandard, right.address) > std::tie(right.reach, right.references, rightStandard, left.address);
			});

			return ranked;
		}

	private:
		const ModuleImage& image;
		std::unordered_map<uint64_t, NamePoolCandidate> candidates;
		std::unordered_set<uint64_t> rejected;
	};

	bool ReachesNoneEntry(const ModuleImage& image, uint64_t node)
	{
		for (int depth = 0; depth < nameWalkDepth; depth++)
		{
			if (!PointerValidation::IsPlausiblePointer(node))
				return false;

			std::array<char, nameWalkSize> head{};
			image.Read(node, head.data(), head.size());

			if (std::string_view(head.data(), head.size()).find("None") != std::string_view::npos)
				return true;

			std::memcpy(&node, head.data(), sizeof(node));
		}

		return false;
	}

	std::pair<std::vector<NamePoolCandidate>, std::string> SearchNamePools(const ModuleImage& image, const std::unordered_map<uint64_t, int>& references)
	{
		NamePoolCandidates candidates(image);

		std::vector<uint64_t> targets;

		for (const auto& [target, count] : references)
			targets.push_back(target);

		ForEachBatch(targets, [&](const std::span<const uint64_t> batch)
		{
			PrefetchPointerChains(image, batch, poolBlockOffsets, nameWalkDepth);

			for (const auto target : batch)
				candidates.AddWithTarget(target, references.at(target));
		});

		if (!candidates.Empty())
			return { candidates.Ranked(), "code references" };

		for (const auto target : image.AnchorTargets(nameAnchors))
		{
			if (image.IsData(target))
				candidates.AddWithTarget(target, 0);
		}

		if (!candidates.Empty())
			return { candidates.Ranked(), "string references" };

		for (const auto& region : image.DataRegions())
		{
			if (!region.writable)
				continue;

			for (size_t offset = 0; offset + sizeof(uint64_t) <= region.bytes.size(); offset += sizeof(uint64_t))
			{
				uint64_t value = 0;
				std::memcpy(&value, region.bytes.data() + offset, sizeof(value));

				if (!ReachesNoneEntry(image, value))
					continue;

				for (const int blocksOffset : poolBlockOffsets)
				{
					if (offset >= static_cast<size_t>(blocksOffset))
						candidates.Add(region.start + offset - blocksOffset, 0);
				}
			}
		}

		return { candidates.Ranked(), "a scan of the module's data" };
	}

	bool IsPlausibleName(const std::string& name)
	{
		return name.size() >= 2 && name.size() <= 64 && name != "None" && std::ranges::all_of(name, [](const unsigned char character) { return character >= 0x20 && character < 0x7F; });
	}

	std::string ObjectNameAt(const Process& process, NamePool& names, const uint64_t objectAddress, const int nameOffset)
	{
		if (!PointerValidation::IsPlausiblePointer(objectAddress))
			return {};

		const auto comparisonIndex = process.Read<uint32_t>(objectAddress + nameOffset);

		if (comparisonIndex == 0 || comparisonIndex > 0x3FFFFFFF)
			return {};

		const auto& name = names.Resolve(comparisonIndex);

		return IsPlausibleName(name) ? name : std::string();
	}

	std::string ObjectName(const Process& process, NamePool& names, const uint64_t objectAddress, const std::span<const int> nameOffsets)
	{
		for (const int nameOffset : nameOffsets)
		{
			auto name = ObjectNameAt(process, names, objectAddress, nameOffset);

			if (!name.empty())
				return name;
		}

		return {};
	}

	bool IsCoreUObjectName(const std::string& name)
	{
		return EngineName::Equals(name, "CoreUObject") || EngineName::Equals(name, "/Script/CoreUObject");
	}

	bool IsNamedCoreUObject(const Process& process, NamePool& names, const uint64_t objectAddress)
	{
		return std::ranges::any_of(firstObjectNameOffsets, [&](const int nameOffset) { return IsCoreUObjectName(ObjectNameAt(process, names, objectAddress, nameOffset)); });
	}

	bool IsCoreUObjectPackage(const Process& process, NamePool& names, const uint64_t objectAddress)
	{
		for (const int nameOffset : firstObjectNameOffsets)
		{
			if (!IsCoreUObjectName(ObjectNameAt(process, names, objectAddress, nameOffset)))
				continue;

			const bool packageClass =
				std::ranges::any_of(objectClassOffsets, [&](const int classOffset) { return EngineName::Equals(ObjectNameAt(process, names, process.Read<uint64_t>(objectAddress + classOffset), nameOffset), "Package"); });

			if (packageClass)
				return true;
		}

		return false;
	}

	bool HasCountHeader(const ModuleImage& image, const uint64_t address)
	{
		std::array<int32_t, 8> counts{};
		image.Read(address, counts.data(), sizeof(counts));

		for (size_t index = 2; index + 1 < counts.size(); index++)
		{
			const int32_t first = counts[index];
			const int32_t second = counts[index + 1];

			if ((first > 0 && first <= second && second <= maxObjectCount) || (second > 0 && second <= first && first <= maxObjectCount))
				return true;
		}

		std::array<int32_t, 2> countsBefore{};
		image.Read(address - sizeof(countsBefore), countsBefore.data(), sizeof(countsBefore));

		const auto [maxElementsBefore, numElementsBefore] = countsBefore;

		if (numElementsBefore > 0 && numElementsBefore <= maxElementsBefore && maxElementsBefore <= maxObjectCount)
			return true;

		std::array<int32_t, 2> inlineCounts{};
		image.Read(address + inlineCountOffset, inlineCounts.data(), sizeof(inlineCounts));

		const auto [numElements, numChunks] = inlineCounts;

		return numElements > 0 && numElements <= maxObjectCount && numChunks == (numElements + inlineElementsPerChunk - 1) / inlineElementsPerChunk;
	}

	std::optional<ObjectArray> ReadObjectArray(const Process& process, const uint64_t address)
	{
		ObjectArrayLayout layout;

		const auto firstItems = ObjectArrayDetection::DetectArrayHeader(process, address, layout);
		if (!firstItems || !ObjectArrayDetection::DetectItemLayout(process, *firstItems, layout))
			return std::nullopt;

		auto objects = ObjectArray::Read(process, address, layout);
		if (!objects || objects->Count() <= 0)
			return std::nullopt;

		return std::move(*objects);
	}

	std::optional<std::pair<int, int32_t>> ScoreObjectArray(const Process& process, const uint64_t address, NamePool* names)
	{
		const auto objects = ReadObjectArray(process, address);
		if (!objects)
			return std::nullopt;

		const int sampleCount = std::min(objects->Count(), sampledObjectCount);

		int vtableHits = 0;

		for (int32_t index = 0; index < sampleCount; index++)
		{
			if (ObjectArrayDetection::HasImageVtable(process, objects->ObjectAddress(index)))
				vtableHits++;
		}

		const bool startsWithCoreUObject = names && IsCoreUObjectPackage(process, *names, objects->ObjectAddress(0));

		if (!startsWithCoreUObject && vtableHits < requiredVtableHits)
			return std::nullopt;

		std::unordered_set<std::string> resolvedNames;

		for (int32_t index = 0; names && index < std::min(objects->Count(), namedObjectCount); index++)
		{
			auto name = ObjectName(process, *names, objects->ObjectAddress(index), objectNameOffsets);

			if (!name.empty())
				resolvedNames.insert(std::move(name));
		}

		return std::pair((startsWithCoreUObject ? 100000 : 0) + vtableHits * 100 + static_cast<int>(resolvedNames.size()), objects->Count());
	}

	std::vector<uint64_t> SampleIndices(const ObjectArray& objects)
	{
		constexpr uint64_t maximumSamples = 64;

		const auto count = static_cast<uint64_t>(objects.Count());
		const uint64_t sampleCount = std::min(count, maximumSamples);

		std::vector<uint64_t> indices;

		for (uint64_t sample = 1; sample <= sampleCount; sample++)
			indices.push_back(sample * (count - 1) / sampleCount);

		return indices;
	}

	bool ObjectsKnowTheirIndex(const Process& process, const ObjectArray& objects)
	{
		std::array<int, 16> matchesBySlot{};
		int objectCount = 0;

		for (const uint64_t index : SampleIndices(objects))
		{
			const auto objectAddress = objects.ObjectAddress(static_cast<int32_t>(index));

			if (!ObjectArrayDetection::HasImageVtable(process, objectAddress))
				continue;

			std::array<uint32_t, 16> header{};
			process.Read(objectAddress, header.data(), sizeof(header));

			objectCount++;

			for (size_t slot = 2; slot < header.size(); slot++)
				matchesBySlot[slot] += header[slot] == index;
		}

		return objectCount >= minimumIndexedObjects && std::ranges::max(matchesBySlot) * 10 >= objectCount * 8;
	}

	uint64_t MetaClassOf(const Process& process, const uint64_t objectAddress, const int classOffset)
	{
		constexpr int maximumClassDepth = 4;

		uint64_t current = objectAddress;

		for (int depth = 0; depth < maximumClassDepth; depth++)
		{
			const auto objectClass = process.Read<uint64_t>(current + classOffset);

			if (!ObjectArrayDetection::HasImageVtable(process, objectClass))
				return 0;

			if (objectClass == current)
				return current;

			current = objectClass;
		}

		return 0;
	}

	bool LacksTheClasses(const Process& process, const ObjectArray& objects)
	{
		const auto allObjects = objects.ReadAllObjectAddresses();
		const std::unordered_set<uint64_t> knownObjects(allObjects.begin(), allObjects.end());

		for (const int classOffset : objectClassOffsets)
		{
			int classCount = 0;
			int missingCount = 0;

			for (const uint64_t index : SampleIndices(objects))
			{
				const auto objectAddress = allObjects[index];

				if (!ObjectArrayDetection::HasImageVtable(process, objectAddress) || !MetaClassOf(process, objectAddress, classOffset))
					continue;

				classCount++;
				missingCount += !knownObjects.contains(process.Read<uint64_t>(objectAddress + classOffset));
			}

			if (classCount >= minimumIndexedObjects)
				return missingCount * 2 > classCount;
		}

		return false;
	}

	struct FoundObjectArray
	{
		uint64_t address = 0;
		uint64_t pointerXorKey = 0;
		uint64_t keyAddress = 0;
		bool isIndexed = false;
	};

	std::optional<FoundObjectArray> SearchObjectArray(const ModuleImage& image, const std::unordered_map<uint64_t, int>& references, NamePool* names)
	{
		std::vector<std::pair<std::pair<int, int32_t>, uint64_t>> scored;

		std::vector<uint64_t> candidates;

		const auto collect = [&](const uint64_t address)
		{
			if (image.IsHeapPointer(image.ReadPointer(address)) && HasCountHeader(image, address))
				candidates.push_back(address);
		};

		const auto consider = [&](const uint64_t address)
		{
			const auto score = ScoreObjectArray(image.GetProcess(), address, names);

			if (score)
				scored.emplace_back(*score, address);
		};

		for (const auto& region : image.DataRegions())
		{
			if (!region.writable)
				continue;

			for (uint64_t address = region.start; address + sizeof(uint64_t) <= region.End(); address += sizeof(uint64_t))
				collect(address);
		}

		for (const auto& [target, count] : references)
		{
			const bool scannedAlready = std::ranges::any_of(image.DataRegions(), [target](const ImageRegion& region) { return region.writable && target >= region.start && target < region.End(); });

			if (!scannedAlready)
				collect(target);
		}

		ForEachBatch(candidates, [&](const std::span<const uint64_t> batch)
		{
			PrefetchObjectArrays(image, batch);
			std::ranges::for_each(batch, consider);
		});

		std::ranges::stable_sort(scored, std::ranges::greater{}, &std::pair<std::pair<int, int32_t>, uint64_t>::first);

		std::optional<FoundObjectArray> unindexed;

		for (const auto& [score, address] : scored)
		{
			const auto objects = ReadObjectArray(image.GetProcess(), address);
			if (!objects)
				continue;

			if (ObjectsKnowTheirIndex(image.GetProcess(), *objects))
				return FoundObjectArray{ .address = address, .isIndexed = true };

			if (!unindexed && !LacksTheClasses(image.GetProcess(), *objects))
				unindexed = FoundObjectArray{ .address = address };
		}

		return unindexed;
	}

	struct XorLoad
	{
		uint64_t listLocation = 0;
		uint64_t key = 0;
		uint64_t keyAddress = 0;

		auto operator<=>(const XorLoad&) const = default;
	};

	std::map<XorLoad, int> CollectXorLoads(const ModuleImage& image)
	{
		constexpr size_t loadSize = 7;
		constexpr size_t longestXorSize = 7;

		std::map<XorLoad, int> loads;

		if (image.GetProcess().IsArm64())
			return loads;

		for (const auto& region : image.CodeRegions())
		{
			const auto& code = region.bytes;

			for (size_t offset = 0; offset + loadSize + longestXorSize <= code.size(); offset++)
			{
				const bool isPointerLoad = (code[offset] == 0x48 || code[offset] == 0x4C) && code[offset + 1] == 0x8B && (code[offset + 2] & 0xC7) == 0x05;

				if (!isPointerLoad)
					continue;

				const uint8_t targetRegister = (code[offset + 2] >> 3) & 7;
				const bool usesHighRegister = code[offset] == 0x4C;
				const uint8_t xorPrefix = usesHighRegister ? 0x49 : 0x48;

				const uint8_t* next = code.data() + offset + loadSize;

				const auto operandAddress = [&](const size_t instructionOffset)
				{
					int32_t displacement = 0;
					std::memcpy(&displacement, code.data() + instructionOffset + 3, sizeof(displacement));

					return region.start + instructionOffset + loadSize + static_cast<int64_t>(displacement);
				};

				const uint64_t target = operandAddress(offset);

				if (!image.IsData(target))
					continue;

				const bool isMemoryXor = next[0] == code[offset] && next[1] == 0x33 && next[2] == code[offset + 2];

				if (isMemoryXor)
				{
					const uint64_t otherTarget = operandAddress(offset + loadSize);

					if (otherTarget == target || !image.IsData(otherTarget))
						continue;

					const uint64_t value = image.ReadPointer(target);
					const uint64_t otherValue = image.ReadPointer(otherTarget);

					if (value != 0 && otherValue != 0)
					{
						loads[{ target, otherValue, otherTarget }]++;
						loads[{ otherTarget, value, target }]++;
					}

					continue;
				}

				int32_t key = 0;

				if (next[0] != xorPrefix)
					continue;

				if (next[1] == 0x35 && !usesHighRegister && targetRegister == 0)
					std::memcpy(&key, next + 2, sizeof(key));
				else if (next[1] == 0x81 && next[2] == (0xF0 | targetRegister))
					std::memcpy(&key, next + 3, sizeof(key));
				else if (next[1] == 0x83 && next[2] == (0xF0 | targetRegister))
					key = static_cast<int8_t>(next[3]);
				else
					continue;

				if (key != 0)
					loads[{ target, static_cast<uint64_t>(static_cast<int64_t>(key)) }]++;
			}
		}

		return loads;
	}

	constexpr int maximumListOffset = 0x40;

	std::optional<FoundObjectArray> SearchObfuscatedObjectArray(const ModuleImage& image)
	{
		constexpr int minimumLoadCount = 2;

		const auto& process = image.GetProcess();

		for (const auto& [load, count] : CollectXorLoads(image))
		{
			if (count < minimumLoadCount || !image.IsHeapPointer(image.ReadPointer(load.listLocation) ^ load.key))
				continue;

			for (int listOffset = 0; listOffset <= maximumListOffset; listOffset += sizeof(uint64_t))
			{
				const uint64_t address = load.listLocation - listOffset;

				ObjectArrayLayout layout;
				layout.pointerXorKey = load.key;

				if (!image.IsData(address) || !ObjectArrayDetection::DetectObjectArray(process, address, layout) || layout.objectsOffset != listOffset)
					continue;

				const auto objects = ObjectArray::Read(process, address, layout);

				if (objects && ObjectsKnowTheirIndex(process, *objects))
					return FoundObjectArray{ .address = address, .pointerXorKey = load.key, .keyAddress = load.keyAddress, .isIndexed = true };
			}
		}

		return std::nullopt;
	}

	std::string XorKeyText(const Process& process, const uint64_t key, const uint64_t keyAddress)
	{
		if (!keyAddress)
			return std::format("XOR 0x{:X}", key);

		const auto location = OffsetFinder::FoundAt(process, {}, keyAddress, {});
		const auto module = location.module.empty() ? std::string() : location.module + "+";

		return std::format("XOR 0x{:X}, read from {}0x{:X}, so it can change when the game restarts", key, module, location.rva);
	}

	bool LeadsToObjects(const Process& process, const uint64_t gObjects, const ObjectArrayLayout& layout, const Decryption* decryption)
	{
		if (ObjectArrayDetection::HoldsObjects(process, gObjects, layout, decryption))
			return true;

		auto detectedLayout = layout;

		return ObjectArrayDetection::DetectObjectArray(process, gObjects, detectedLayout, decryption) && ObjectArrayDetection::HoldsObjects(process, gObjects, detectedLayout, decryption);
	}

	uint64_t FirstObject(const Process& process, const uint64_t gObjects, const uint64_t pointerXorKey, const Decryption* decryption)
	{
		ObjectArrayLayout layout;
		layout.pointerXorKey = pointerXorKey;

		if (!ObjectArrayDetection::DetectObjectArray(process, gObjects, layout, decryption))
			return 0;

		const auto objects = ObjectArray::Read(process, gObjects, layout, decryption);

		return objects && objects->Count() > 0 ? objects->ObjectAddress(0) : 0;
	}

	std::optional<NamePool> OpenNamePool(const Process& process, const uint64_t gNames, const Decryption* decryption)
	{
		if (!gNames)
			return std::nullopt;

		const auto layout = ProbeNamePool(process, gNames);
		if (!layout)
			return std::nullopt;

		return NamePool(process, gNames, *layout, false, decryption);
	}

	std::optional<Module> FindEngineModule(const Process& process, const std::string_view engineModule)
	{
		for (const auto& module : process.GameModules())
		{
			std::string_view stem = module.name;
			stem = stem.substr(0, stem.rfind('.'));

			if (stem.starts_with("lib"))
				stem.remove_prefix(3);

			const size_t targetEnd = stem.find('-');
			if (targetEnd == std::string_view::npos)
				continue;

			const size_t segmentEnd = stem.find('-', targetEnd + 1);
			const auto segment = stem.substr(targetEnd + 1, segmentEnd == std::string_view::npos ? std::string_view::npos : segmentEnd - targetEnd - 1);

			if (TextHelpers::EqualsIgnoreCase(segment, engineModule))
				return module;
		}

		return std::nullopt;
	}

	std::vector<Module> SearchModules(const Process& process, const std::string_view engineModule)
	{
		std::vector<Module> modules{ process.MainModule() };

		if (auto module = FindEngineModule(process, engineModule))
			modules.push_back(std::move(*module));

		return modules;
	}

	std::string ModuleList(const std::vector<Module>& modules)
	{
		std::string text = "the main module";

		for (size_t index = 1; index < modules.size(); index++)
			text += " or " + modules[index].name;

		return text;
	}

	class ImageCache
	{
	public:
		explicit ImageCache(const Process& process) : process(process) {}

		[[nodiscard]] const ModuleImage& Image(const Module& module)
		{
			auto& image = images[module.baseAddress];

			if (!image)
			{
				DumpProgress::ReportStep("Reading " + module.name);
				image = std::make_unique<ModuleImage>(process, module);
			}

			return *image;
		}

		[[nodiscard]] const std::unordered_map<uint64_t, int>& References(const ModuleImage& image)
		{
			const auto [found, inserted] = references.try_emplace(image.Base());

			if (inserted)
			{
				DumpProgress::ReportStep("Collecting the data the code uses");
				found->second = image.CountDataReferences();
			}

			return found->second;
		}

	private:
		const Process& process;
		std::map<uint64_t, std::unique_ptr<ModuleImage>> images;
		std::map<uint64_t, std::unordered_map<uint64_t, int>> references;
	};

	void Report(OffsetFinder::GlobalsSearch& search, const Process& process, const std::string& name, const uint64_t address, const std::string& method)
	{
		search.found.push_back(OffsetFinder::FoundAt(process, name, address, method));
	}
}

std::expected<uint64_t, std::string> OffsetFinder::FindWithHook(const Process& process, const Decryption& decryption, const std::string& name)
{
	const auto address = decryption.Find(name);
	if (!address)
		return std::unexpected(std::format("the decryption script's Find[\"{}\"] found nothing", name));

	if (!process.IsInsideGameModule(*address))
		return std::unexpected(std::format("the decryption script's Find[\"{}\"] returned 0x{:X}, outside the game's modules", name, *address));

	return *address;
}

OffsetFinder::GlobalsSearch OffsetFinder::FindGlobals(const Process& process, const Decryption* decryption, const bool findGNames, const bool findGObjects, const uint64_t knownGNames, const uint64_t knownGObjects)
{
	GlobalsSearch search;

	if (!findGNames && !findGObjects)
		return search;

	ImageCache images(process);

	const bool namesFromHook = decryption && decryption->HasFindHook("GNames");
	const bool objectsFromHook = decryption && decryption->HasFindHook("GObjects");

	uint64_t gNames = knownGNames;
	std::vector<NamePoolCandidate> nameCandidates;
	std::string namesMethod;

	if (findGNames && namesFromHook)
	{
		const auto found = FindWithHook(process, *decryption, "GNames");

		if (found)
			gNames = *found;
		else
			search.failures.push_back("GNames: " + found.error());

		namesMethod = "the decryption script's Find hook";
	}
	else if (findGNames)
	{
		const auto modules = SearchModules(process, "Core");

		for (const auto& module : modules)
		{
			const auto& image = images.Image(module);

			const auto& references = images.References(image);

			DumpProgress::ReportStep("Finding GNames");
			std::tie(nameCandidates, namesMethod) = SearchNamePools(image, references);

			if (!nameCandidates.empty())
				break;
		}

		if (nameCandidates.empty())
			search.failures.push_back("GNames: no name pool was found in " + ModuleList(modules));
		else
			gNames = nameCandidates.front().address;
	}

	uint64_t gObjects = knownGObjects;
	uint64_t pointerXorKey = 0;

	if (findGObjects && objectsFromHook)
	{
		const auto found = FindWithHook(process, *decryption, "GObjects");

		if (found)
		{
			gObjects = decryption->Apply(DecryptionPoint::GObjectsAddress, *found, *found);
			Report(search, process, "GObjects", *found, "the decryption script's Find hook");
		}
		else
		{
			search.failures.push_back("GObjects: " + found.error());
		}
	}
	else if (findGObjects)
	{
		auto names = OpenNamePool(process, gNames, findGNames && !namesFromHook ? nullptr : decryption);

		const auto modules = SearchModules(process, "CoreUObject");

		std::optional<FoundObjectArray> found;

		for (const auto& module : modules)
		{
			const auto& image = images.Image(module);
			const auto& references = images.References(image);

			DumpProgress::ReportStep("Finding GObjects");

			const auto candidate = SearchObjectArray(image, references, names ? &*names : nullptr);

			if (candidate && (!found || candidate->isIndexed))
				found = candidate;

			if (found && found->isIndexed)
				break;
		}

		for (size_t index = 0; index < modules.size() && !(found && found->isIndexed); index++)
		{
			DumpProgress::ReportStep("Finding GObjects in the code");

			if (const auto obfuscated = SearchObfuscatedObjectArray(images.Image(modules[index])))
				found = obfuscated;
		}

		if (found)
		{
			const bool hookDecrypts = decryption && decryption->HasHook(DecryptionPoint::GObjectsObjects);
			const auto method = found->pointerXorKey ? "code that decodes its list pointer with " + XorKeyText(process, found->pointerXorKey, found->keyAddress) : std::string("a scan of the module's data");

			gObjects = found->address;
			pointerXorKey = hookDecrypts ? 0 : found->pointerXorKey;

			Report(search, process, "GObjects", gObjects, method);
			search.found.back().pointerXorKey = pointerXorKey;
		}
		else
		{
			search.failures.push_back("GObjects: no object array was found in " + ModuleList(modules));
		}
	}

	if (nameCandidates.size() > 1 && gObjects)
	{
		const auto firstObject = FirstObject(process, gObjects, pointerXorKey, findGObjects && !objectsFromHook ? nullptr : decryption);

		const auto confirmed = std::ranges::find_if(nameCandidates, [&](const NamePoolCandidate& candidate)
		{
			NamePool names(process, candidate.address, candidate.layout, false);
			return IsNamedCoreUObject(process, names, firstObject);
		});

		if (confirmed != nameCandidates.end())
			gNames = confirmed->address;
	}

	if (findGNames && gNames)
		Report(search, process, "GNames", gNames, namesMethod);

	return search;
}

namespace
{
	constexpr std::array<std::string_view, 5> transitionAnchors{
		"LoadingMessage",
		"SavingMessage",
		"Waiting to connect...",
		"PrecachingMessage",
		"ConnectingMessage",
	};

	constexpr std::array<std::string_view, 7> transitionSignatures{
		"40 55 56 57 48 8D 6C 24 ? 48 81 EC ? ? ? ? 80 B9 ? ? ? ? 00 48 8B F2 48 8B F9",
		"48 8B C4 48 89 58 ? 48 89 70 ? 48 89 78 ? 4C 89 70 ? 55 48 8B EC 48 83 EC ? 80 B9 ? ? ? ? ? 4C 8B F2",
		"48 89 54 24 ? 55 57 41 54 41 55 48 8D AC 24",
		"48 89 74 24 ? 57 48 83 EC ? 80 B9 ? ? ? ? ? 48 8B F2 48 8B F9 0F 85 ? ? ? ? 8B 41",
		"48 89 74 24 ? 57 48 81 EC ? ? ? ? 80 B9 ? ? ? ? ? 48 8B F2 48 8B F9 0F 85",
		"48 89 74 24 ? 57 48 81 EC ? ? ? ? 80 B9 ? ? ? ? ? 48 8B F2",
		"48 89 5C 24 ? 48 89 74 24 ? 57 48 81 EC ? ? ? ? 48 8B F2 48 8B F9 80 B9",
	};

	constexpr int firstTransitionIndex = 0x40;
	constexpr int lastTransitionIndex = 0xBF;
	constexpr int maximumBranchDepth = 4;
	constexpr size_t maximumVisitedFunctions = 64;
	constexpr size_t branchScanSize = 0x1000;

	uint64_t ResolveThunk(const ModuleImage& image, const uint64_t entry)
	{
		if (image.GetProcess().IsArm64())
		{
			const auto thunk = image.CodeAt(entry, 5 * Arm64Code::instructionSize);

			return Arm64Code::ResolveThunk(thunk, entry, [&image](const uint64_t address) { return image.ReadPointer(address); });
		}

		const auto code = image.CodeAt(entry, 6);

		int32_t displacement = 0;

		if (code.size() >= 5 && code[0] == 0xE9)
		{
			std::memcpy(&displacement, code.data() + 1, sizeof(displacement));
			return entry + 5 + static_cast<int64_t>(displacement);
		}

		if (code.size() >= 2 && code[0] == 0xEB)
			return entry + 2 + static_cast<int8_t>(code[1]);

		if (code.size() >= 6 && code[0] == 0xFF && code[1] == 0x25)
		{
			std::memcpy(&displacement, code.data() + 2, sizeof(displacement));
			return image.GetProcess().Read<uint64_t>(entry + 6 + static_cast<int64_t>(displacement));
		}

		return entry;
	}

	std::vector<uint64_t> BranchTargets(const ModuleImage& image, const uint64_t function)
	{
		const auto range = image.FunctionContaining(function);
		const uint64_t functionSize = range.end > function ? range.end - function : branchScanSize;
		const auto code = image.CodeAt(function, std::min<uint64_t>(functionSize, branchScanSize));

		std::vector<uint64_t> targets;

		if (image.GetProcess().IsArm64())
		{
			for (size_t offset = 0; offset + Arm64Code::instructionSize <= code.size(); offset += Arm64Code::instructionSize)
			{
				const auto branch = Arm64Code::BranchTarget(Arm64Code::InstructionAt(code, offset), function + offset);
				if (!branch)
					continue;

				const uint64_t target = ResolveThunk(image, *branch);

				if (target != function && image.IsFunctionStart(target))
					targets.push_back(target);
			}

			return targets;
		}

		for (size_t offset = 0; offset + 5 <= code.size(); offset++)
		{
			if (code[offset] != 0xE8 && code[offset] != 0xE9)
				continue;

			int32_t displacement = 0;
			std::memcpy(&displacement, code.data() + offset + 1, sizeof(displacement));

			const auto target = function + offset + 5 + static_cast<int64_t>(displacement);

			if (target != function && image.IsFunctionStart(target))
				targets.push_back(target);
		}

		return targets;
	}

	std::optional<uint64_t> FindTransitionHelper(const ModuleImage& image)
	{
		std::unordered_map<uint64_t, size_t> anchorByString;

		for (size_t anchorIndex = 0; anchorIndex < transitionAnchors.size(); anchorIndex++)
		{
			for (const auto address : image.StringAddresses(transitionAnchors[anchorIndex]))
				anchorByString.emplace(address, anchorIndex);
		}

		std::unordered_set<uint64_t> strings;

		for (const auto& [address, anchorIndex] : anchorByString)
			strings.insert(address);

		std::unordered_map<uint64_t, std::pair<std::unordered_set<size_t>, int>> functionScores;

		for (const auto& [reference, stringAddress] : image.ReferencesTo(strings))
		{
			auto& [anchors, referenceCount] = functionScores[image.PrimaryFunction(image.FunctionContaining(reference))];

			anchors.insert(anchorByString.at(stringAddress));
			referenceCount++;
		}

		const auto best = std::ranges::max_element(functionScores, [](const auto& left, const auto& right) { return std::pair(left.second.first.size(), left.second.second) < std::pair(right.second.first.size(), right.second.second); });

		if (best == functionScores.end() || best->second.first.size() < 2)
			return std::nullopt;

		return best->first;
	}

	bool ReachesFunction(const ModuleImage& image, const uint64_t start, const std::function<bool(uint64_t)>& isTarget, const int depth)
	{
		std::vector<uint64_t> frontier{ start };
		std::unordered_set<uint64_t> visited{ start };

		for (int level = 0; level <= depth && !frontier.empty(); level++)
		{
			if (std::ranges::any_of(frontier, isTarget))
				return true;

			std::vector<uint64_t> next;

			for (const auto function : frontier)
			{
				for (const auto target : BranchTargets(image, function))
				{
					if (visited.size() < maximumVisitedFunctions && visited.insert(target).second)
						next.push_back(target);
				}
			}

			frontier = std::move(next);
		}

		return false;
	}

	std::expected<OffsetFinder::FoundOffset, std::string> SearchWorld(Engine& engine, const ModuleImage& image)
	{
		const auto& process = engine.GetProcess();
		const auto* decryption = engine.GetDecryption();

		if (decryption && decryption->HasFindHook("GWorld"))
		{
			const auto found = OffsetFinder::FindWithHook(process, *decryption, "GWorld");
			if (!found)
				return std::unexpected(found.error());

			return OffsetFinder::FoundAt(process, "GWorld", *found, "the decryption script's Find hook");
		}

		if (decryption && decryption->HasHook(DecryptionPoint::GWorld))
			return std::unexpected("GWorld is encrypted (the decryption script has a GWorld hook); add Find[\"GWorld\"] to find it");

		const auto worldClass = engine.FindClass("World");
		if (!worldClass)
			return std::unexpected("there's no World class among the objects");

		std::unordered_set<uint64_t> worlds;

		engine.ForEachObject([&](const UObject& object)
		{
			if (object.IsA(*worldClass) && !EngineName::StartsWith(object.NameString(), "Default__"))
				worlds.insert(object.Address());
		});

		if (worlds.empty())
			return std::unexpected("no World is loaded yet");

		std::unordered_set<uint64_t> holders;

		for (const auto& region : image.DataRegions())
		{
			if (!region.writable)
				continue;

			for (size_t offset = 0; offset + sizeof(uint64_t) <= region.bytes.size(); offset += sizeof(uint64_t))
			{
				uint64_t value = 0;
				std::memcpy(&value, region.bytes.data() + offset, sizeof(value));

				if (worlds.contains(value))
					holders.insert(region.start + offset);
			}
		}

		if (holders.size() == 1)
			return OffsetFinder::FoundAt(process, "GWorld", *holders.begin(), "the only global holding the World");

		std::unordered_set<uint64_t> referenced;

		for (const auto target : image.AnchorTargets(worldAnchors))
		{
			const bool holdsWorld = holders.empty() ? image.IsData(target) && worlds.contains(image.ReadPointer(target)) : holders.contains(target);

			if (holdsWorld)
				referenced.insert(target);
		}

		if (referenced.size() == 1)
			return OffsetFinder::FoundAt(process, "GWorld", *referenced.begin(), "string references");

		if (holders.empty())
			return std::unexpected("no global holds the World object");

		return std::unexpected(std::format("{} globals hold the World object and string references didn't single one out", holders.size()));
	}

	std::expected<OffsetFinder::FoundOffset, std::string> SearchGameEngine(Engine& engine, const ModuleImage& image)
	{
		const auto& process = engine.GetProcess();
		const auto* decryption = engine.GetDecryption();

		if (decryption && decryption->HasFindHook("GEngine"))
		{
			const auto found = OffsetFinder::FindWithHook(process, *decryption, "GEngine");
			if (!found)
				return std::unexpected(found.error());

			return OffsetFinder::FoundAt(process, "GEngine", *found, "the decryption script's Find hook");
		}

		if (decryption && decryption->HasHook(DecryptionPoint::GEngine))
			return std::unexpected("GEngine is encrypted (the decryption script has a GEngine hook); add Find[\"GEngine\"] to find it");

		const auto engineClass = engine.FindClass("Engine");
		if (!engineClass)
			return std::unexpected("there's no Engine class among the objects");

		std::unordered_set<uint64_t> engines;

		engine.ForEachObject([&](const UObject& object)
		{
			if (object.IsA(*engineClass) && !EngineName::StartsWith(object.NameString(), "Default__"))
				engines.insert(object.Address());
		});

		if (engines.empty())
			return std::unexpected("no Engine object exists yet");

		std::unordered_set<uint64_t> holders;

		for (const auto& region : image.DataRegions())
		{
			if (!region.writable)
				continue;

			for (size_t offset = 0; offset + sizeof(uint64_t) <= region.bytes.size(); offset += sizeof(uint64_t))
			{
				uint64_t value = 0;
				std::memcpy(&value, region.bytes.data() + offset, sizeof(value));

				if (engines.contains(value))
					holders.insert(region.start + offset);
			}
		}

		if (holders.empty())
			return std::unexpected("no global holds the Engine object");

		if (holders.size() == 1)
			return OffsetFinder::FoundAt(process, "GEngine", *holders.begin(), "the only global holding the Engine");

		std::unordered_map<uint64_t, size_t> referenceCounts;

		for (const auto& [instruction, target] : image.ReferencesTo(holders))
			referenceCounts[target]++;

		uint64_t mostReferenced = 0;
		size_t mostReferences = 0;
		size_t secondReferences = 0;

		for (const auto& [holder, references] : referenceCounts)
		{
			if (references > mostReferences)
			{
				secondReferences = mostReferences;
				mostReferences = references;
				mostReferenced = holder;
			}
			else if (references > secondReferences)
				secondReferences = references;
		}

		if (mostReferences > 0 && mostReferences > secondReferences * 2)
		{
			const auto method = std::format("the most referenced of {} globals holding the Engine ({} references)", holders.size(), mostReferences);

			return OffsetFinder::FoundAt(process, "GEngine", mostReferenced, method);
		}

		return std::unexpected(std::format("{} globals hold the Engine object and code references didn't single one out", holders.size()));
	}

	std::expected<OffsetFinder::FoundOffset, std::string> SearchWorldSignificanceManagers(Engine& engine, const ModuleImage& image)
	{
		constexpr std::array<std::string_view, 2> anchors{ "SignificanceManager", "/Script/SignificanceManager" };
		constexpr int64_t scanWindow = 0x400;
		constexpr size_t instructionSize = 7;

		constexpr std::array<std::array<uint8_t, 3>, 6> ripOperands{ {
			{ 0x48, 0x8B, 0x05 },
			{ 0x48, 0x8B, 0x0D },
			{ 0x48, 0x8B, 0x15 },
			{ 0x48, 0x8D, 0x05 },
			{ 0x48, 0x8D, 0x0D },
			{ 0x48, 0x8D, 0x15 },
		} };

		const auto& process = engine.GetProcess();
		const auto* decryption = engine.GetDecryption();

		if (decryption && decryption->HasFindHook("WorldSignificanceManagers"))
		{
			const auto found = OffsetFinder::FindWithHook(process, *decryption, "WorldSignificanceManagers");
			if (!found)
				return std::unexpected(found.error());

			return OffsetFinder::FoundAt(process, "WorldSignificanceManagers", *found, "the decryption script's Find hook");
		}

		const auto worldClass = engine.FindClass("World");
		if (!worldClass)
			return std::unexpected("there's no World class among the objects");

		std::unordered_set<uint64_t> objects;
		std::unordered_set<uint64_t> worlds;

		engine.ForEachObject([&](const UObject& object)
		{
			objects.insert(object.Address());

			if (object.IsA(*worldClass) && !EngineName::StartsWith(object.NameString(), "Default__"))
				worlds.insert(object.Address());
		});

		if (worlds.empty())
			return std::unexpected("no World is loaded yet");

		std::unordered_set<uint64_t> inspected;
		uint64_t bestCandidate = 0;
		size_t bestWorldCount = 0;
		std::string_view foundAnchor;

		const auto consider = [&](const uint64_t candidate, const std::string_view anchor)
		{
			if (!image.IsData(candidate) || !inspected.insert(candidate).second)
				return;

			const auto entries = OffsetFinder::SignificanceMapWorlds(engine, candidate);

			const bool valid = std::ranges::all_of(entries, [&](const auto& entry) { return worlds.contains(entry.first) && objects.contains(entry.second); });

			if (valid && entries.size() > bestWorldCount)
			{
				bestCandidate = candidate;
				bestWorldCount = entries.size();
				foundAnchor = anchor;
			}
		};

		for (const auto anchor : anchors)
		{
			if (bestCandidate != 0)
				break;

			for (const auto& [reference, literal] : image.ReferencesTo(image.StringAddresses(anchor)))
			{
				const uint64_t windowStart = reference - std::min<uint64_t>(reference - image.Base(), scanWindow);
				const uint64_t windowEnd = reference + scanWindow;

				if (process.IsArm64())
				{
					for (const auto candidate : image.ReferencedAddresses(windowStart, windowEnd))
						consider(candidate, anchor);

					continue;
				}

				const auto window = image.CodeAt(windowStart, static_cast<size_t>(windowEnd - windowStart));

				for (size_t position = 0; position + instructionSize <= window.size(); position++)
				{
					const bool ripOperand = std::ranges::any_of(ripOperands, [&](const auto& operand) { return std::equal(operand.begin(), operand.end(), window.begin() + position); });

					if (!ripOperand)
						continue;

					int32_t displacement = 0;
					std::memcpy(&displacement, window.data() + position + 3, sizeof(displacement));

					consider(windowStart + position + instructionSize + static_cast<int64_t>(displacement), anchor);
				}
			}
		}

		if (bestCandidate == 0)
			return std::unexpected("no global near the \"SignificanceManager\" or \"/Script/SignificanceManager\" references holds a map of Worlds to significance managers");

		return OffsetFinder::FoundAt(process, "WorldSignificanceManagers", bestCandidate, std::format("the map of Worlds to significance managers next to \"{}\", {} World{}", foundAnchor, bestWorldCount, bestWorldCount == 1 ? "" : "s"));
	}

	std::expected<OffsetFinder::FoundOffset, std::string> SearchDrawTransition(Engine& engine, const ModuleImage& image)
	{
		const auto& process = engine.GetProcess();

		uint64_t defaultViewport = 0;

		engine.ForEachObject([&](const UObject& object)
		{
			if (!defaultViewport && EngineName::Equals(object.NameString(), "Default__GameViewportClient") && EngineName::Equals(object.Class().NameString(), "GameViewportClient"))
				defaultViewport = object.Address();
		});

		if (!defaultViewport)
			return std::unexpected("there's no Default__GameViewportClient among the objects");

		const auto vtable = process.Read<uint64_t>(defaultViewport);
		if (!image.IsInside(vtable))
			return std::unexpected("Default__GameViewportClient has no vtable in this module");

		std::array<uint64_t, lastTransitionIndex - firstTransitionIndex + 1> entries{};
		process.Read(vtable + firstTransitionIndex * sizeof(uint64_t), entries.data(), sizeof(entries));

		const auto found = [&](const size_t entryIndex, const std::string& reason)
		{
			const int index = firstTransitionIndex + static_cast<int>(entryIndex);

			return OffsetFinder::FoundAt(process, "DrawTransition", entries[entryIndex], std::format("GameViewportClient vtable index 0x{:X}, {}", index, reason), index);
		};

		if (const auto* decryption = engine.GetDecryption(); decryption && decryption->HasFindHook("DrawTransition"))
		{
			const auto function = OffsetFinder::FindWithHook(process, *decryption, "DrawTransition");
			if (!function)
				return std::unexpected(function.error());

			for (size_t entryIndex = 0; entryIndex < entries.size(); entryIndex++)
			{
				if (entries[entryIndex] == *function || (image.IsInside(entries[entryIndex]) && ResolveThunk(image, entries[entryIndex]) == *function))
					return found(entryIndex, "the decryption script's Find hook");
			}

			return std::unexpected("the function from Find[\"DrawTransition\"] isn't in the GameViewportClient vtable");
		}

		const auto knownPrologue = BytePattern::Parse(std::string(transitionSignatures.front()));

		const auto helper = FindTransitionHelper(image);

		if (helper && knownPrologue)
		{
			const auto isTarget = [&](const uint64_t function)
			{
				const auto code = image.CodeAt(function, knownPrologue->Size());

				return function == *helper || (code.size() == knownPrologue->Size() && knownPrologue->Matches(code.data()));
			};

			for (int depth = 0; depth <= maximumBranchDepth; depth++)
			{
				for (size_t entryIndex = 0; entryIndex < entries.size(); entryIndex++)
				{
					if (image.IsInside(entries[entryIndex]) && ReachesFunction(image, ResolveThunk(image, entries[entryIndex]), isTarget, depth))
						return found(entryIndex, "reaches the loading screen strings");
				}
			}
		}

		for (const auto signature : transitionSignatures)
		{
			const auto pattern = BytePattern::Parse(std::string(signature));
			if (!pattern)
				continue;

			std::optional<std::pair<uint64_t, size_t>> firstMatch;

			for (size_t entryIndex = 0; entryIndex < entries.size(); entryIndex++)
			{
				for (const auto target : { entries[entryIndex], ResolveThunk(image, entries[entryIndex]) })
				{
					const auto range = image.FunctionContaining(target);
					if (range.start != target || range.end <= target)
						continue;

					const auto code = image.CodeAt(target, range.end - target);

					for (size_t offset = 0; offset + pattern->Size() <= code.size(); offset++)
					{
						const uint64_t match = target + offset;

						if (!pattern->Matches(code.data() + offset))
							continue;

						const auto function = image.IsFunctionStart(match) ? match : image.FunctionContaining(match).start;

						if (function == target && (!firstMatch || std::pair(match, entryIndex) < *firstMatch))
							firstMatch = std::pair(match, entryIndex);
					}
				}
			}

			if (firstMatch)
				return found(firstMatch->second, "a known prologue");
		}

		if (!helper)
			return std::unexpected("the loading screen strings aren't referenced together, and no known prologue is in the vtable");

		return std::unexpected("no GameViewportClient vtable entry reaches the loading screen strings");
	}
}

OffsetFinder::FoundOffset OffsetFinder::FoundAt(const Process& process, std::string name, const uint64_t address, std::string method, const int vtableIndex)
{
	const Module* module = process.GameModuleAt(address);
	const bool isMainModule = !module || module->baseAddress == process.MainModule().baseAddress;
	const uint64_t moduleBase = isMainModule ? process.MainModule().baseAddress : module->baseAddress;

	return { std::move(name), address - moduleBase, std::move(method), vtableIndex, isMainModule ? std::string() : module->name, std::nullopt };
}

void OffsetFinder::UpdatePointerXorKey(const Process& process, const uint64_t gObjects, EngineConfig& config, const Decryption* decryption)
{
	const bool hookDecrypts = decryption && decryption->HasHook(DecryptionPoint::GObjectsObjects);

	if (hookDecrypts || process.IsArm64() || LeadsToObjects(process, gObjects, config.objectArray, decryption))
		return;

	const auto decodesWith = [&](const uint64_t key)
	{
		auto layout = config.objectArray;
		layout.pointerXorKey = key;

		return LeadsToObjects(process, gObjects, layout, decryption);
	};

	if (config.objectArray.pointerXorKey && decodesWith(0))
	{
		config.objectArray.pointerXorKey = 0;
		Logger::Log(LogLevel::Info, "FINDER", "The list pointer of GObjects isn't encoded, so the saved XOR key is left out");
		return;
	}

	ImageCache images(process);

	for (const auto& module : SearchModules(process, "CoreUObject"))
	{
		for (const auto& [load, count] : CollectXorLoads(images.Image(module)))
		{
			const bool isInHeader = load.listLocation >= gObjects && load.listLocation - gObjects <= maximumListOffset;

			if (!isInHeader || !decodesWith(load.key))
				continue;

			config.objectArray.pointerXorKey = load.key;
			Logger::Log(LogLevel::Info, "FINDER", "The list pointer of GObjects is decoded with %s", XorKeyText(process, load.key, load.keyAddress).c_str());
			return;
		}
	}
}

void OffsetFinder::Apply(EngineConfig& config, const FoundOffset& found)
{
	config.SetOffsetRva(found.name, found.rva, found.module);

	if (found.pointerXorKey)
		config.objectArray.pointerXorKey = *found.pointerXorKey;

	if (found.name == "ProcessEvent")
		config.processEventIndex = found.vtableIndex;

	if (found.name == "DrawTransition")
		config.drawTransitionIndex = found.vtableIndex;
}

std::vector<std::pair<uint64_t, uint64_t>> OffsetFinder::SignificanceMapWorlds(Engine& engine, const uint64_t mapAddress)
{
	constexpr uint64_t objectPointerMask = 0x0000FFFFFFFFFFFF;
	constexpr int32_t maximumElements = 4096;
	constexpr uint64_t inlineFlagsOffset = 0x10;
	constexpr uint64_t secondaryFlagsOffset = 0x20;
	constexpr std::array valueOffsets{ uint64_t{ 0x8 }, uint64_t{ 0x10 } };
	constexpr uint64_t hashFieldsSize = 0x8;

	const auto& process = engine.GetProcess();

	const auto data = process.Read<uint64_t>(mapAddress);
	const auto count = process.Read<int32_t>(mapAddress + 8);
	const auto capacity = process.Read<int32_t>(mapAddress + 12);

	if (count <= 0 || count > capacity || capacity > maximumElements || !PointerValidation::IsPlausiblePointer(data))
		return {};

	const auto secondaryFlags = process.Read<uint64_t>(mapAddress + secondaryFlagsOffset);
	const uint64_t flagsAddress = secondaryFlags != 0 ? secondaryFlags : mapAddress + inlineFlagsOffset;

	std::vector<uint32_t> allocationFlags((static_cast<size_t>(count) + 31) / 32);

	if (!process.Read(flagsAddress, allocationFlags.data(), allocationFlags.size() * sizeof(uint32_t)))
		return {};

	for (const uint64_t valueOffset : valueOffsets)
	{
		const uint64_t stride = valueOffset + sizeof(uint64_t) + hashFieldsSize;

		std::vector<uint8_t> elements(static_cast<size_t>(count) * stride);

		if (!process.Read(data, elements.data(), elements.size()))
			continue;

		std::vector<std::pair<uint64_t, uint64_t>> entries;
		bool valid = true;

		for (int32_t index = 0; index < count && valid; index++)
		{
			if (((allocationFlags[index / 32] >> (index % 32)) & 1) == 0)
				continue;

			uint64_t manager = 0;
			std::memcpy(&manager, elements.data() + index * stride + valueOffset, sizeof(manager));

			manager &= objectPointerMask;

			if (manager == 0)
				continue;

			if (!PointerValidation::IsPlausiblePointer(manager))
			{
				valid = false;
				continue;
			}

			const UObject managerObject(&engine, manager);
			const UObject world = managerObject.Outer();

			if (world.Address() == 0 || !world.IsA("World"))
			{
				valid = false;
				continue;
			}

			entries.emplace_back(world.Address(), manager);
		}

		if (valid && !entries.empty())
			return entries;
	}

	return {};
}

OffsetFinder::GlobalsSearch OffsetFinder::FindEngineOffsets(Engine& engine, const bool findGWorld, const bool findGEngine, const bool findDrawTransition, const bool findWorldSignificanceManagers)
{
	GlobalsSearch search;

	if (!findGWorld && !findGEngine && !findDrawTransition && !findWorldSignificanceManagers)
		return search;

	const auto& process = engine.GetProcess();

	ImageCache images(process);

	const auto record = [&](const std::string& name, const std::string_view engineModule, const auto& searchImage)
	{
		const auto modules = SearchModules(process, engineModule);

		std::string error;

		for (const auto& module : modules)
		{
			const auto& image = images.Image(module);

			DumpProgress::ReportStep("Finding " + name);

			auto result = searchImage(image);

			if (result)
			{
				search.found.push_back(std::move(*result));
				return;
			}

			error = std::move(result.error());
		}

		if (modules.size() > 1)
			error += std::format(" (searched {})", ModuleList(modules));

		search.failures.push_back(name + ": " + error);
	};

	if (findGWorld)
		record("GWorld", "Engine", [&](const ModuleImage& image) { return SearchWorld(engine, image); });

	if (findGEngine)
		record("GEngine", "Engine", [&](const ModuleImage& image) { return SearchGameEngine(engine, image); });

	if (findDrawTransition)
		record("DrawTransition", "Engine", [&](const ModuleImage& image) { return SearchDrawTransition(engine, image); });

	if (findWorldSignificanceManagers)
		record("WorldSignificanceManagers", "SignificanceManager", [&](const ModuleImage& image) { return SearchWorldSignificanceManagers(engine, image); });

	return search;
}

std::optional<OffsetFinder::GlobalsSearch> OffsetFinder::FindOnProvider(const Process& process, const EngineConfig& config, const Decryption* decryption)
{
	constexpr std::array<std::string_view, 7> usedOffsets{ "GNames", "GObjects", "ProcessEvent", "GWorld", "GEngine", "DrawTransition", "WorldSignificanceManagers" };

	if (!config.autoVersion || (decryption && !decryption->HookNames().empty()))
		return std::nullopt;

	const auto offsets = process.FindOffsetsOnProvider();
	if (!offsets)
		return std::nullopt;

	GlobalsSearch search;
	search.version = ParseEngineVersion(offsets->engineVersion);

	for (const auto& found : offsets->found)
	{
		if (std::ranges::contains(usedOffsets, found.name) && !config.IsOffsetIgnored(found.name))
			search.found.push_back({ found.name, found.rva, found.method, found.vtableIndex, found.module, std::nullopt });
	}

	for (const auto& failure : offsets->failures)
	{
		const auto name = failure.substr(0, failure.find(':'));

		if (std::ranges::contains(usedOffsets, name) && !config.IsOffsetIgnored(name))
			search.failures.push_back(failure);
	}

	const bool foundGlobals = std::ranges::contains(search.found, "GNames", &FoundOffset::name) && std::ranges::contains(search.found, "GObjects", &FoundOffset::name);

	const bool unknownVersion = !offsets->engineVersion.empty() && !search.version;

	if (!foundGlobals || unknownVersion)
		return std::nullopt;

	return search;
}

OffsetFinder::GlobalsSearch OffsetFinder::FindAll(const Process& process, const EngineConfig& config, const std::shared_ptr<Decryption>& decryption)
{
	const ProviderPageHold pageHold(process);

	auto engineConfig = config;

	if (config.autoVersion)
	{
		const auto hookNames = decryption ? decryption->HookNames() : std::vector<std::string>();

		std::erase_if(engineConfig.memberOffsetOverrides, [&hookNames](const auto& entry) { return !std::ranges::contains(hookNames, entry.first); });
	}

	const auto providerSearch = FindOnProvider(process, config, decryption.get());

	auto search = providerSearch ? GlobalsSearch{} : FindGlobals(process, decryption.get(), !config.IsOffsetIgnored("GNames"), !config.IsOffsetIgnored("GObjects"), 0, 0);

	for (const auto& found : search.found)
	{
		Logger::Log(LogLevel::Info, "FINDER", "Found %s at RVA 0x%llX (%s)", found.name.c_str(), static_cast<unsigned long long>(found.rva), found.method.c_str());

		Apply(engineConfig, found);
	}

	for (const auto& failure : search.failures)
		Logger::Log(LogLevel::Warning, "FINDER", "Not found: %s", failure.c_str());

	std::erase_if(engineConfig.offsets, [foundByProvider = providerSearch.has_value()](const OffsetLocation& offset)
	{
		const bool isProviderGlobal = foundByProvider && (offset.name == "GNames" || offset.name == "GObjects");
		const bool isEngineOffset = offset.name == "GWorld" || offset.name == "GEngine" || offset.name == "ProcessEvent" || offset.name == "DrawTransition" || offset.name == "WorldSignificanceManagers";

		return !offset.ignored && (isProviderGlobal || isEngineOffset);
	});

	engineConfig.detectionDone = false;

	if (!config.IsOffsetIgnored("ProcessEvent"))
		engineConfig.processEventIndex = -1;

	if (!config.IsOffsetIgnored("DrawTransition"))
		engineConfig.drawTransitionIndex = -1;

	auto engine = Engine::Create(process, engineConfig, decryption, providerSearch);

	if (!engine)
	{
		search.failures.push_back("GWorld, GEngine, ProcessEvent and DrawTransition: the engine couldn't be set up to look for them: " + engine.error());
		return search;
	}

	for (const auto& found : (*engine)->FoundOffsets())
	{
		if (!std::ranges::contains(search.found, found.name, &FoundOffset::name))
			search.found.push_back(found);
	}

	std::ranges::copy((*engine)->OffsetFailures(), std::back_inserter(search.failures));

	const auto& setUpConfig = (*engine)->Config();

	if (setUpConfig.versionFound || !setUpConfig.autoVersion)
		search.version = setUpConfig.version;

	search.memberOffsets = (*engine)->MeasuredMembers();
	search.notFoundMembers = (*engine)->NotFoundMembers();
	search.changedMemberOffsets = (*engine)->Config().measuredMemberOffsets;

	for (const auto& [memberPath, value] : search.memberOffsets)
		Logger::Log(LogLevel::Info, "FINDER", "Found %s at 0x%X", memberPath.c_str(), value);

	return search;
}
