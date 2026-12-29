#include "Core/Code/CodeSearch.hpp"

#include "Core/Base/TextHelpers.hpp"

#include <capstone/capstone.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>

namespace
{
	constexpr size_t readChunkSize = 0x400000;
	constexpr size_t maximumStringLength = 1024;
	constexpr size_t minimumStringLength = 4;
	constexpr size_t maximumInstructionSize = 15;
	constexpr size_t arm64InstructionSize = 4;
	constexpr size_t arm64PageLifetime = 64;
	constexpr uint64_t unknownFunctionWindow = 0x40;

	bool IsTextCharacter(const uint32_t character)
	{
		return (character >= 0x20 && character < 0x7F) || character == '\t' || character == '\n' || character == '\r';
	}

	std::string ReadableText(const std::string_view text)
	{
		std::string readable;

		for (const char character : text)
		{
			if (character == '\n')
				readable += "\\n";
			else if (character == '\r')
				readable += "\\r";
			else if (character == '\t')
				readable += "\\t";
			else
				readable += character;
		}

		return readable;
	}

	bool HasTarget(const std::vector<uint64_t>& targets, const uint64_t address)
	{
		return std::ranges::binary_search(targets, address);
	}

	class Disassembler
	{
	public:
		Disassembler(const cs_arch architecture, const cs_mode mode, const uint64_t startAddress) : address(startAddress)
		{
			if (cs_open(architecture, mode, &handle) != CS_ERR_OK)
				return;

			cs_option(handle, CS_OPT_DETAIL, CS_OPT_ON);
			instruction = cs_malloc(handle);
		}

		Disassembler(const Disassembler&) = delete;

		Disassembler& operator=(const Disassembler&) = delete;

		~Disassembler()
		{
			if (instruction)
				cs_free(instruction, 1);

			if (handle)
				cs_close(&handle);
		}

		[[nodiscard]] bool IsReady() const { return instruction != nullptr; }

		const cs_insn* Next(const uint8_t*& bytes, size_t& remaining) { return cs_disasm_iter(handle, &bytes, &remaining, &address, instruction) ? instruction : nullptr; }

	private:
		csh handle = 0;
		cs_insn* instruction = nullptr;
		uint64_t address = 0;
	};

	std::optional<uint64_t> X86Target(const cs_insn& instruction)
	{
		const auto& details = instruction.detail->x86;

		for (int index = 0; index < details.op_count; index++)
		{
			const auto& operand = details.operands[index];

			if (operand.type == X86_OP_MEM && operand.mem.base == X86_REG_RIP)
				return instruction.address + instruction.size + static_cast<uint64_t>(operand.mem.disp);

			if (operand.type == X86_OP_MEM && operand.mem.base == X86_REG_INVALID && operand.mem.index == X86_REG_INVALID && operand.mem.disp > 0xFFFF)
				return static_cast<uint32_t>(operand.mem.disp);

			const bool isBranch = std::ranges::any_of(std::span(instruction.detail->groups, instruction.detail->groups_count), [](const uint8_t group) { return group == CS_GRP_JUMP || group == CS_GRP_CALL; });

			if (operand.type == X86_OP_IMM && isBranch)
				return static_cast<uint64_t>(operand.imm);
		}

		return std::nullopt;
	}

	struct Arm64Pages
	{
		std::array<uint64_t, 32> pages{};
		std::array<size_t, 32> positions{};
		std::array<bool, 32> known{};
	};

	std::optional<uint64_t> Arm64Target(const uint32_t opcode, const uint64_t address, const size_t position, Arm64Pages& pages)
	{
		const auto signExtend = [](const uint64_t value, const int bits) { return static_cast<uint64_t>(static_cast<int64_t>(value << (64 - bits)) >> (64 - bits)); };
		const uint32_t destination = opcode & 0x1F;
		const uint32_t source = opcode >> 5 & 0x1F;

		if ((opcode & 0x7C000000) == 0x14000000)
			return address + (signExtend(opcode & 0x3FFFFFF, 26) << 2);

		const bool isConditionalBranch = (opcode & 0xFF000010) == 0x54000000 || (opcode & 0x7E000000) == 0x34000000;

		if (isConditionalBranch)
			return address + (signExtend(opcode >> 5 & 0x7FFFF, 19) << 2);

		const bool isPageAddress = (opcode & 0x9F000000) == 0x90000000;
		const bool isNearAddress = (opcode & 0x9F000000) == 0x10000000;

		if (isPageAddress || isNearAddress)
		{
			const uint64_t immediate = signExtend((opcode >> 5 & 0x7FFFF) << 2 | (opcode >> 29 & 3), 21);

			if (isNearAddress)
				return address + immediate;

			pages.pages[destination] = (address & ~uint64_t{ 0xFFF }) + (immediate << 12);
			pages.positions[destination] = position;
			pages.known[destination] = true;

			return std::nullopt;
		}

		const bool isKnownPage = pages.known[source] && position - pages.positions[source] <= arm64PageLifetime;

		if ((opcode & 0xFF800000) == 0x91000000 && isKnownPage)
		{
			const uint64_t immediate = opcode >> 10 & 0xFFF;

			return pages.pages[source] + (opcode & 0x400000 ? immediate << 12 : immediate);
		}

		if ((opcode & 0x3B000000) == 0x39000000 && isKnownPage)
		{
			const bool isWideVector = (opcode & 0x04800000) == 0x04800000;
			const uint32_t scale = isWideVector ? 4 : opcode >> 30;

			return pages.pages[source] + (static_cast<uint64_t>(opcode >> 10 & 0xFFF) << scale);
		}

		return std::nullopt;
	}
}

CodeSearch::CodeSearch(const Process& process) : process(process), scanner(process), functions(scanner.ReadFunctionRanges())
{
	std::ranges::sort(functions, {}, &PatternScanner::FunctionRange::start);

	const auto& module = process.MainModule();
	const uint64_t moduleEnd = module.baseAddress + module.size;

	uint32_t signature = 0;
	process.Read(module.baseAddress, &signature, sizeof(signature));

	constexpr uint32_t elfSignature = 0x464C457F;
	uint8_t elfClass = 2;

	if (signature == elfSignature)
		process.Read(module.baseAddress + 4, &elfClass, sizeof(elfClass));

	if (signature != elfSignature)
	{
		const auto headerOffset = process.Read<uint32_t>(module.baseAddress + 0x3C);
		const auto optionalHeaderMagic = process.Read<uint16_t>(module.baseAddress + headerOffset + 0x18);

		pointerSize = optionalHeaderMagic == 0x10B ? 4 : 8;
	}
	else
	{
		pointerSize = elfClass == 1 ? 4 : 8;
	}

	std::vector<std::pair<uint64_t, uint64_t>> codeRanges;

	for (const auto& region : scanner.CodeRegions())
		codeRanges.emplace_back(region.start, region.start + region.bytes.size());

	std::ranges::sort(codeRanges);

	uint64_t cursor = module.baseAddress;

	for (const auto& [codeStart, codeEnd] : codeRanges)
	{
		if (codeStart > cursor)
			dataRegions.push_back({ cursor, codeStart - cursor });

		cursor = std::max(cursor, codeEnd);
	}

	if (cursor < moduleEnd)
		dataRegions.push_back({ cursor, moduleEnd - cursor });
}

void CodeSearch::VisitData(const std::function<bool(uint64_t start, const std::vector<uint8_t>& bytes, size_t searched)>& visit) const
{
	constexpr size_t overlap = maximumStringLength * sizeof(char16_t);

	for (const auto& region : dataRegions)
	{
		for (uint64_t offset = 0; offset < region.size; offset += readChunkSize)
		{
			const size_t searched = std::min<uint64_t>(readChunkSize, region.size - offset);

			std::vector<uint8_t> bytes(std::min<uint64_t>(searched + overlap, region.size - offset));
			process.Read(region.start + offset, bytes.data(), bytes.size());

			if (!visit(region.start + offset, bytes, searched))
				return;
		}
	}
}

std::vector<CodeSearch::GameString> CodeSearch::FindStrings(const std::string_view part, const size_t limit) const
{
	std::vector<GameString> strings;

	const auto addString = [&](const uint64_t address, std::string text, const bool wide)
	{
		if (text.size() >= minimumStringLength && TextHelpers::ContainsIgnoreCase(text, part))
			strings.push_back({ address, ReadableText(text), wide });
	};

	VisitData([&](const uint64_t start, const std::vector<uint8_t>& bytes, const size_t searched)
	{
		const auto characterAt = [&bytes](const size_t position, const size_t size) -> uint32_t
		{
			if (position + size > bytes.size())
				return 0;

			return size == 1 ? bytes[position] : bytes[position] | bytes[position + 1] << 8;
		};

		for (const size_t characterSize : { size_t{ 1 }, size_t{ 2 } })
		{
			for (size_t position = 0; position < searched && strings.size() < limit;)
			{
				const bool startsInside = position >= characterSize && IsTextCharacter(characterAt(position - characterSize, characterSize));

				if (startsInside || !IsTextCharacter(characterAt(position, characterSize)))
				{
					position += characterSize;
					continue;
				}

				std::string text;
				size_t end = position;

				for (uint32_t character = characterAt(end, characterSize); IsTextCharacter(character) && text.size() < maximumStringLength; character = characterAt(end, characterSize))
				{
					text += static_cast<char>(character);
					end += characterSize;
				}

				if (characterAt(end, characterSize) == 0)
					addString(start + position, std::move(text), characterSize == 2);

				position = end + characterSize;
			}
		}

		return strings.size() < limit;
	});

	return strings;
}

std::optional<CodeSearch::GameString> CodeSearch::StringAt(const uint64_t address) const
{
	const bool isData = std::ranges::any_of(dataRegions, [address](const DataRegion& region) { return address >= region.start && address < region.start + region.size; });

	if (!isData)
		return std::nullopt;

	std::array<uint8_t, 256> bytes{};
	process.Read(address, bytes.data(), bytes.size());

	for (const size_t characterSize : { size_t{ 1 }, size_t{ 2 } })
	{
		std::string text;

		for (size_t position = 0; position + characterSize <= bytes.size(); position += characterSize)
		{
			const uint32_t character = characterSize == 1 ? bytes[position] : bytes[position] | bytes[position + 1] << 8;

			if (!IsTextCharacter(character))
			{
				if (character == 0 && text.size() >= minimumStringLength)
					return GameString{ address, ReadableText(text), characterSize == 2 };

				break;
			}

			text += static_cast<char>(character);
		}
	}

	return std::nullopt;
}

std::optional<CodeSearch::Function> CodeSearch::FunctionAt(const uint64_t address) const
{
	const auto next = std::ranges::upper_bound(functions, address, {}, &PatternScanner::FunctionRange::start);

	if (next == functions.begin())
		return std::nullopt;

	const auto& function = *std::prev(next);

	if (address >= function.end)
		return std::nullopt;

	return Function{ function.start, function.end };
}

std::expected<std::vector<CodeSearch::Instruction>, std::string> CodeSearch::Disassemble(const uint64_t address, const size_t count) const
{
	const bool isArm64 = process.IsArm64();

	Disassembler disassembler(isArm64 ? CS_ARCH_ARM64 : CS_ARCH_X86, isArm64 ? CS_MODE_LITTLE_ENDIAN : pointerSize == 4 ? CS_MODE_32 : CS_MODE_64, address);

	if (!disassembler.IsReady())
		return std::unexpected("The disassembler couldn't be started.");

	std::vector<uint8_t> code(count * maximumInstructionSize);

	if (!process.Read(address, code.data(), code.size()))
	{
		const bool isCode = std::ranges::any_of(scanner.CodeRegions(), [address](const PatternScanner::CodeRegion& region) { return address >= region.start && address < region.start + region.bytes.size(); });

		if (!isCode && std::ranges::all_of(code, [](const uint8_t byte) { return byte == 0; }))
			return std::unexpected(std::format("0x{:X} can't be read.", address));
	}

	std::vector<Instruction> instructions;
	Arm64Pages pages;

	const uint8_t* cursor = code.data();
	size_t remaining = code.size();

	while (instructions.size() < count)
	{
		const auto* decoded = disassembler.Next(cursor, remaining);
		if (!decoded)
			break;

		Instruction instruction{ .address = decoded->address, .text = std::string(decoded->mnemonic) };

		if (decoded->op_str[0] != '\0')
			instruction.text += std::string(" ") + decoded->op_str;

		for (int index = 0; index < decoded->size; index++)
			instruction.bytes += std::format("{}{:02X}", index == 0 ? "" : " ", decoded->bytes[index]);

		if (isArm64)
		{
			uint32_t opcode = 0;
			std::memcpy(&opcode, decoded->bytes, sizeof(opcode));

			instruction.target = Arm64Target(opcode, decoded->address, instructions.size(), pages);
		}
		else
		{
			instruction.target = X86Target(*decoded);
		}

		instructions.push_back(std::move(instruction));
	}

	if (instructions.empty())
		return std::unexpected(std::format("There is no valid instruction at 0x{:X}.", address));

	return instructions;
}

std::optional<CodeSearch::Reference> CodeSearch::VerifyX86(const uint64_t operandAddress, const uint64_t target) const
{
	const auto function = FunctionAt(operandAddress);
	const uint64_t start = function ? function->start : operandAddress - unknownFunctionWindow;
	const size_t size = operandAddress - start + maximumInstructionSize;

	std::vector<uint8_t> code(size);
	process.Read(start, code.data(), code.size());

	const uint64_t firstStart = function ? start : operandAddress - 8;

	for (uint64_t candidateStart = firstStart; candidateStart < operandAddress; candidateStart++)
	{
		Disassembler disassembler(CS_ARCH_X86, pointerSize == 4 ? CS_MODE_32 : CS_MODE_64, candidateStart);

		if (!disassembler.IsReady())
			return std::nullopt;

		const uint8_t* cursor = code.data() + (candidateStart - start);
		size_t remaining = code.size() - (candidateStart - start);

		while (const auto* decoded = disassembler.Next(cursor, remaining))
		{
			if (decoded->address > operandAddress)
				break;

			if (decoded->address + decoded->size <= operandAddress)
				continue;

			const auto text = decoded->op_str[0] == '\0' ? std::string(decoded->mnemonic) : std::format("{} {}", decoded->mnemonic, decoded->op_str);
			const bool usesTarget = X86Target(*decoded) == target || text.contains(std::format("0x{:x}", target));

			if (usesTarget)
				return Reference{ .address = decoded->address, .target = target, .function = function ? std::optional(function->start) : std::nullopt, .text = text };

			break;
		}

		if (function)
			break;
	}

	return std::nullopt;
}

void CodeSearch::FindX86References(const PatternScanner::CodeRegion& region, const std::vector<uint64_t>& targets, const size_t limit, std::vector<Reference>& references) const
{
	constexpr std::array<uint64_t, 4> trailingSizes{ 0, 1, 2, 4 };

	const auto& bytes = region.bytes;
	const uint64_t lowest = targets.front();
	const uint64_t highest = targets.back();

	for (size_t position = 1; position + sizeof(int32_t) <= bytes.size() && references.size() < limit; position++)
	{
		int32_t displacement = 0;
		std::memcpy(&displacement, bytes.data() + position, sizeof(displacement));

		const uint64_t operandAddress = region.start + position;
		const uint64_t relative = operandAddress + sizeof(displacement) + static_cast<uint64_t>(static_cast<int64_t>(displacement));
		std::optional<uint64_t> target;

		if (relative + trailingSizes.back() >= lowest && relative <= highest)
		{
			for (const auto trailingSize : trailingSizes)
			{
				if (HasTarget(targets, relative + trailingSize))
				{
					target = relative + trailingSize;
					break;
				}
			}
		}

		if (!target && pointerSize == 4 && HasTarget(targets, static_cast<uint32_t>(displacement)))
			target = static_cast<uint32_t>(displacement);

		if (!target)
			continue;

		if (auto reference = VerifyX86(operandAddress, *target))
			references.push_back(std::move(*reference));
	}
}

void CodeSearch::FindArm64References(const PatternScanner::CodeRegion& region, const std::vector<uint64_t>& targets, const size_t limit, std::vector<Reference>& references) const
{
	Arm64Pages pages;

	for (size_t position = 0; position + arm64InstructionSize <= region.bytes.size() && references.size() < limit; position += arm64InstructionSize)
	{
		uint32_t opcode = 0;
		std::memcpy(&opcode, region.bytes.data() + position, sizeof(opcode));

		const uint64_t address = region.start + position;
		const auto target = Arm64Target(opcode, address, position / arm64InstructionSize, pages);

		if (!target || !HasTarget(targets, *target))
			continue;

		const auto function = FunctionAt(address);
		const auto decoded = Disassemble(address, 1);

		references.push_back({ .address = address, .target = *target, .function = function ? std::optional(function->start) : std::nullopt, .text = decoded ? decoded->front().text : std::string() });
	}
}

void CodeSearch::FindDataReferences(const std::vector<uint64_t>& targets, const size_t limit, std::vector<Reference>& references) const
{
	VisitData([&](const uint64_t start, const std::vector<uint8_t>& bytes, const size_t searched)
	{
		const size_t firstPosition = (pointerSize - start % pointerSize) % pointerSize;

		for (size_t position = firstPosition; position < searched && position + pointerSize <= bytes.size(); position += pointerSize)
		{
			uint64_t pointer = 0;
			std::memcpy(&pointer, bytes.data() + position, pointerSize);

			if (!HasTarget(targets, pointer))
				continue;

			references.push_back({ .kind = ReferenceKind::Data, .address = start + position, .target = pointer, .text = "pointer" });

			if (references.size() >= limit)
				return false;
		}

		return true;
	});
}

std::vector<CodeSearch::Reference> CodeSearch::FindReferences(std::vector<uint64_t> targets, const size_t limit) const
{
	std::ranges::sort(targets);
	targets.erase(std::ranges::unique(targets).begin(), targets.end());

	std::vector<Reference> references;

	if (targets.empty())
		return references;

	for (const auto& region : scanner.CodeRegions())
	{
		if (process.IsArm64())
			FindArm64References(region, targets, limit, references);
		else
			FindX86References(region, targets, limit, references);
	}

	if (references.size() < limit)
		FindDataReferences(targets, limit, references);

	return references;
}
