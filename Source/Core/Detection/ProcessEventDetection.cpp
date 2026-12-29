#include "Core/Detection/ProcessEventDetection.hpp"

#include "Core/Base/Logger.hpp"
#include "Core/Detection/OffsetFinder.hpp"
#include "Core/Engine/Engine.hpp"
#include "Core/Objects/UFunction.hpp"
#include "Core/Objects/UObject.hpp"
#include "Core/System/Arm64Code.hpp"
#include "Core/System/PatternScanner.hpp"

#include <capstone/capstone.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace
{
	constexpr int maximumVtableEntries = 512;
	constexpr size_t nativeCheckRange = 0x400;
	constexpr size_t functionScanRange = 0xF00;
	constexpr uint32_t nativeFlag = 0x400;
	constexpr uint32_t hasOutParmsFlag = 0x400000;
	constexpr std::string_view canJumpFunctionName = "Function /Script/Engine.Character.CanJump";
	constexpr int maximumCallDepth = 10;
	constexpr size_t calleeScanRange = 0x600;
	constexpr size_t maximumCalleeInstructions = 400;
	constexpr std::u16string_view badPropertyText = u"BadProperty";
	constexpr uint32_t execFlag = 0x200;
	constexpr uint64_t unlistedFunctionRange = 0x1000;
	constexpr size_t processEventScanRange = 0x1000;

	enum class RegisterValue
	{
		Object,
		Vtable,
		StackAddress,
	};

	using RegisterValues = std::unordered_map<x86_reg, RegisterValue>;

	struct PendingFunction
	{
		uint64_t address = 0;
		int depth = 0;
	};

	x86_reg FullRegister(const x86_reg reg)
	{
		static const std::unordered_map<x86_reg, x86_reg> parents{
			{ X86_REG_EAX, X86_REG_RAX },
			{ X86_REG_AX, X86_REG_RAX },
			{ X86_REG_AL, X86_REG_RAX },
			{ X86_REG_AH, X86_REG_RAX },
			{ X86_REG_EBX, X86_REG_RBX },
			{ X86_REG_BX, X86_REG_RBX },
			{ X86_REG_BL, X86_REG_RBX },
			{ X86_REG_BH, X86_REG_RBX },
			{ X86_REG_ECX, X86_REG_RCX },
			{ X86_REG_CX, X86_REG_RCX },
			{ X86_REG_CL, X86_REG_RCX },
			{ X86_REG_CH, X86_REG_RCX },
			{ X86_REG_EDX, X86_REG_RDX },
			{ X86_REG_DX, X86_REG_RDX },
			{ X86_REG_DL, X86_REG_RDX },
			{ X86_REG_DH, X86_REG_RDX },
			{ X86_REG_ESI, X86_REG_RSI },
			{ X86_REG_SI, X86_REG_RSI },
			{ X86_REG_SIL, X86_REG_RSI },
			{ X86_REG_EDI, X86_REG_RDI },
			{ X86_REG_DI, X86_REG_RDI },
			{ X86_REG_DIL, X86_REG_RDI },
			{ X86_REG_EBP, X86_REG_RBP },
			{ X86_REG_BP, X86_REG_RBP },
			{ X86_REG_BPL, X86_REG_RBP },
			{ X86_REG_R8D, X86_REG_R8 },
			{ X86_REG_R8W, X86_REG_R8 },
			{ X86_REG_R8B, X86_REG_R8 },
			{ X86_REG_R9D, X86_REG_R9 },
			{ X86_REG_R9W, X86_REG_R9 },
			{ X86_REG_R9B, X86_REG_R9 },
			{ X86_REG_R10D, X86_REG_R10 },
			{ X86_REG_R10W, X86_REG_R10 },
			{ X86_REG_R10B, X86_REG_R10 },
			{ X86_REG_R11D, X86_REG_R11 },
			{ X86_REG_R11W, X86_REG_R11 },
			{ X86_REG_R11B, X86_REG_R11 },
			{ X86_REG_R12D, X86_REG_R12 },
			{ X86_REG_R12W, X86_REG_R12 },
			{ X86_REG_R12B, X86_REG_R12 },
			{ X86_REG_R13D, X86_REG_R13 },
			{ X86_REG_R13W, X86_REG_R13 },
			{ X86_REG_R13B, X86_REG_R13 },
			{ X86_REG_R14D, X86_REG_R14 },
			{ X86_REG_R14W, X86_REG_R14 },
			{ X86_REG_R14B, X86_REG_R14 },
			{ X86_REG_R15D, X86_REG_R15 },
			{ X86_REG_R15W, X86_REG_R15 },
			{ X86_REG_R15B, X86_REG_R15 },
		};

		const auto parent = parents.find(reg);

		return parent == parents.end() ? reg : parent->second;
	}

	bool Holds(const RegisterValues& values, const x86_reg reg, const RegisterValue value)
	{
		const auto found = values.find(FullRegister(reg));

		return found != values.end() && found->second == value;
	}

	void ClobberCallRegisters(RegisterValues& values)
	{
		for (const x86_reg reg : { X86_REG_RAX, X86_REG_RCX, X86_REG_RDX, X86_REG_R8, X86_REG_R9, X86_REG_R10, X86_REG_R11 })
			values.erase(reg);
	}

	std::optional<int> VirtualCallIndex(const cs_x86_op& operand, const RegisterValues& values)
	{
		const bool throughVtable = operand.type == X86_OP_MEM && operand.mem.index == X86_REG_INVALID && Holds(values, operand.mem.base, RegisterValue::Vtable);

		if (!throughVtable || operand.mem.disp < 0 || operand.mem.disp % sizeof(uint64_t) != 0)
			return std::nullopt;

		const auto index = static_cast<int>(operand.mem.disp / sizeof(uint64_t));

		return index < maximumVtableEntries ? std::optional(index) : std::nullopt;
	}

	std::optional<int> FindProcessEventCall(csh disassembler, const Process& process, const uint64_t function, std::deque<PendingFunction>& pending, const int depth)
	{
		std::vector<uint8_t> code(calleeScanRange);
		process.Read(function, code.data(), code.size());

		cs_insn* instruction = cs_malloc(disassembler);
		const uint8_t* cursor = code.data();
		size_t remaining = code.size();
		uint64_t address = function;

		RegisterValues values{ { X86_REG_RCX, RegisterValue::Object } };
		bool calledDirectly = false;
		std::optional<int> index;

		for (size_t count = 0; count < maximumCalleeInstructions && cs_disasm_iter(disassembler, &cursor, &remaining, &address, instruction); count++)
		{
			const auto& details = instruction->detail->x86;
			const auto id = static_cast<x86_insn>(instruction->id);

			if (id == X86_INS_RET || id == X86_INS_INT3)
				break;

			if (id == X86_INS_CALL || id == X86_INS_JMP)
			{
				const cs_x86_op& target = details.operands[0];
				const bool passesObject = Holds(values, X86_REG_RCX, RegisterValue::Object);

				if (id == X86_INS_CALL && passesObject && Holds(values, X86_REG_R8, RegisterValue::StackAddress) && calledDirectly)
				{
					index = VirtualCallIndex(target, values);

					if (index)
						break;
				}

				const bool directTarget = target.type == X86_OP_IMM;
				const auto targetAddress = static_cast<uint64_t>(target.imm);
				const bool leavesFunction = directTarget && (targetAddress < function || targetAddress >= function + calleeScanRange);

				if (directTarget && passesObject && (id == X86_INS_CALL || leavesFunction) && depth < maximumCallDepth && process.IsInsideGameModule(targetAddress))
					pending.push_back({ targetAddress, depth + 1 });

				if (id == X86_INS_JMP && (!directTarget || leavesFunction))
					break;

				if (id == X86_INS_CALL)
				{
					ClobberCallRegisters(values);
					calledDirectly = calledDirectly || directTarget;
				}

				continue;
			}

			const bool stackAddress =
				id == X86_INS_LEA && details.operands[0].type == X86_OP_REG && details.operands[1].mem.index == X86_REG_INVALID && (details.operands[1].mem.base == X86_REG_RSP || details.operands[1].mem.base == X86_REG_RBP);

			if (stackAddress)
			{
				values[FullRegister(details.operands[0].reg)] = RegisterValue::StackAddress;
				continue;
			}

			const bool registerMove = id == X86_INS_MOV && details.op_count == 2 && details.operands[0].type == X86_OP_REG && details.operands[0].size == sizeof(uint64_t);

			if (registerMove)
			{
				const x86_reg destination = FullRegister(details.operands[0].reg);
				const cs_x86_op& source = details.operands[1];

				std::optional<RegisterValue> moved;

				if (source.type == X86_OP_REG)
				{
					if (const auto found = values.find(FullRegister(source.reg)); found != values.end())
						moved = found->second;
				}
				else if (source.type == X86_OP_MEM && source.mem.index == X86_REG_INVALID && source.mem.disp == 0 && Holds(values, source.mem.base, RegisterValue::Object))
				{
					moved = RegisterValue::Vtable;
				}

				if (moved)
					values[destination] = *moved;
				else
					values.erase(destination);

				continue;
			}

			cs_regs readRegisters{};
			cs_regs writtenRegisters{};
			uint8_t readCount = 0;
			uint8_t writtenCount = 0;

			if (cs_regs_access(disassembler, instruction, readRegisters, &readCount, writtenRegisters, &writtenCount) != CS_ERR_OK)
				continue;

			for (uint8_t written = 0; written < writtenCount; written++)
				values.erase(FullRegister(static_cast<x86_reg>(writtenRegisters[written])));
		}

		cs_free(instruction, 1);

		return index;
	}

	std::optional<int> FindIndexThroughCanJump(Engine& engine)
	{
		const auto& process = engine.GetProcess();

		if (engine.Offsets().function.func < 0)
			return std::nullopt;

		const auto canJump = engine.FindObject(canJumpFunctionName);
		if (!canJump)
			return std::nullopt;

		const uint64_t execCanJump = canJump->As<UFunction>().NativeFunction();
		if (!process.IsInsideGameModule(execCanJump))
			return std::nullopt;

		csh disassembler = 0;
		if (cs_open(CS_ARCH_X86, CS_MODE_64, &disassembler) != CS_ERR_OK)
			return std::nullopt;

		cs_option(disassembler, CS_OPT_DETAIL, CS_OPT_ON);

		std::deque<PendingFunction> pending{ { execCanJump, 0 } };
		std::set<uint64_t> visited;
		std::optional<int> index;

		while (!pending.empty() && !index)
		{
			const auto [function, depth] = pending.front();
			pending.pop_front();

			if (!visited.insert(function).second)
				continue;

			index = FindProcessEventCall(disassembler, process, function, pending, depth);
		}

		cs_close(&disassembler);

		if (index)
			Logger::Log(LogLevel::Info, "DETECTION", "ProcessEvent is at vtable index 0x%X, found through ACharacter::execCanJump at 0x%llX", *index, static_cast<unsigned long long>(execCanJump));

		return index;
	}

	uint32_t ReadUInt32(const std::span<const uint8_t> code, const size_t offset)
	{
		uint32_t value = 0;
		std::memcpy(&value, code.data() + offset, sizeof(value));

		return value;
	}

	bool IsTestOperand(const uint8_t modrm)
	{
		const bool usesSib = (modrm & 7) == 4;
		const bool hasTestOpcode = ((modrm >> 3) & 7) == 0;

		return hasTestOpcode && !usesSib;
	}

	bool HasFlagTest(const std::span<const uint8_t> code, const int flagsOffset, const uint32_t mask)
	{
		const int byteIndex = std::countr_zero(mask) / 8;
		const auto byteMask = static_cast<uint8_t>(mask >> (byteIndex * 8));
		const int byteFlagsOffset = flagsOffset + byteIndex;

		for (size_t index = 0; index + 7 <= code.size(); index++)
		{
			const uint8_t opcode = code[index];
			const uint8_t modrm = code[index + 1];

			if ((opcode != 0xF7 && opcode != 0xF6) || !IsTestOperand(modrm))
				continue;

			const uint8_t mode = modrm & 0xC0;

			if (opcode == 0xF7 && mode == 0x80 && index + 10 <= code.size())
			{
				if (ReadUInt32(code, index + 2) == static_cast<uint32_t>(flagsOffset) && ReadUInt32(code, index + 6) == mask)
					return true;
			}
			else if (opcode == 0xF7 && mode == 0x40)
			{
				if (code[index + 2] == static_cast<uint8_t>(flagsOffset) && flagsOffset < 0x80 && ReadUInt32(code, index + 3) == mask)
					return true;
			}
			else if (opcode == 0xF6 && mode == 0x80)
			{
				if (ReadUInt32(code, index + 2) == static_cast<uint32_t>(byteFlagsOffset) && code[index + 6] == byteMask)
					return true;
			}
			else if (opcode == 0xF6 && mode == 0x40)
			{
				if (code[index + 2] == static_cast<uint8_t>(byteFlagsOffset) && byteFlagsOffset < 0x80 && code[index + 3] == byteMask)
					return true;
			}
		}

		return false;
	}

	std::vector<uint64_t> FindWideText(const Process& process, const std::u16string_view text)
	{
		std::vector<uint8_t> pattern;

		for (const char16_t character : text)
		{
			pattern.push_back(static_cast<uint8_t>(character));
			pattern.push_back(static_cast<uint8_t>(character >> 8));
		}

		pattern.push_back(0);
		pattern.push_back(0);

		const Module& mainModule = process.MainModule();
		const uint64_t moduleEnd = mainModule.baseAddress + mainModule.size;
		const std::boyer_moore_horspool_searcher searcher(pattern.begin(), pattern.end());

		std::vector<uint64_t> addresses;
		std::vector<uint8_t> bytes;

		for (const auto& region : process.Regions())
		{
			const uint64_t regionStart = std::max(region.baseAddress, mainModule.baseAddress);
			const uint64_t regionEnd = std::min(region.baseAddress + region.size, moduleEnd);
			const bool readable = !region.protection.empty() && region.protection[0] == 'r';

			if (regionStart >= regionEnd || !readable)
				continue;

			bytes.resize(regionEnd - regionStart);

			if (!process.Read(regionStart, bytes.data(), bytes.size()))
				continue;

			for (auto found = std::search(bytes.begin(), bytes.end(), searcher); found != bytes.end(); found = std::search(found + 1, bytes.end(), searcher))
				addresses.push_back(regionStart + static_cast<uint64_t>(found - bytes.begin()));
		}

		return addresses;
	}

	std::vector<uint64_t> FindAddressLoads(const PatternScanner& scanner, const std::vector<uint64_t>& targets)
	{
		std::vector<uint64_t> loads;

		for (const auto& region : scanner.CodeRegions())
		{
			const auto& code = region.bytes;

			for (size_t offset = 0; offset + 7 <= code.size(); offset++)
			{
				const bool addressLoad = (code[offset] == 0x48 || code[offset] == 0x4C) && code[offset + 1] == 0x8D && (code[offset + 2] & 0xC7) == 0x05;

				if (!addressLoad)
					continue;

				int32_t displacement = 0;
				std::memcpy(&displacement, code.data() + offset + 3, sizeof(displacement));

				const uint64_t target = region.start + offset + 7 + static_cast<int64_t>(displacement);

				if (std::ranges::contains(targets, target))
					loads.push_back(region.start + offset);
			}
		}

		return loads;
	}

	template <typename Visit>
	void DisassembleRange(csh disassembler, const Process& process, const uint64_t start, const uint64_t end, Visit&& visit)
	{
		std::vector<uint8_t> code(end - start);

		if (!process.Read(start, code.data(), code.size()))
			return;

		cs_insn* instruction = cs_malloc(disassembler);
		const uint8_t* cursor = code.data();
		size_t remaining = code.size();
		uint64_t address = start;

		while (cs_disasm_iter(disassembler, &cursor, &remaining, &address, instruction))
			visit(*instruction);

		cs_free(instruction, 1);
	}

	std::optional<int> VirtualSlot(const cs_x86_op& operand)
	{
		const bool throughRegister =
			operand.type == X86_OP_MEM && operand.mem.index == X86_REG_INVALID && operand.mem.base != X86_REG_INVALID && operand.mem.base != X86_REG_RIP && operand.mem.base != X86_REG_RSP && operand.mem.base != X86_REG_RBP;

		if (!throughRegister || operand.mem.disp < 0 || operand.mem.disp % sizeof(uint64_t) != 0)
			return std::nullopt;

		const auto slot = static_cast<int>(operand.mem.disp / sizeof(uint64_t));

		return slot < maximumVtableEntries ? std::optional(slot) : std::nullopt;
	}

	bool TestsExecFlag(const cs_insn& instruction, const int flagsOffset)
	{
		const auto& details = instruction.detail->x86;
		const auto id = static_cast<x86_insn>(instruction.id);

		if ((id != X86_INS_TEST && id != X86_INS_BT) || details.op_count != 2 || details.operands[0].type != X86_OP_MEM || details.operands[1].type != X86_OP_IMM)
			return false;

		const auto& memory = details.operands[0].mem;
		const auto immediate = static_cast<uint64_t>(details.operands[1].imm);
		const uint64_t mask = id == X86_INS_BT ? uint64_t{ 1 } << (immediate & 31) : immediate;

		if (memory.index != X86_REG_INVALID || memory.base == X86_REG_INVALID)
			return false;

		if (memory.disp == flagsOffset)
			return (mask & execFlag) != 0;

		return memory.disp == flagsOffset + 1 && details.operands[0].size == 1 && (mask & (execFlag >> 8)) != 0;
	}

	std::vector<int> ExecutorCallSlots(csh disassembler, const Process& process, const uint64_t start, const uint64_t end, const int flagsOffset)
	{
		std::unordered_map<x86_reg, uint64_t> registerValues;
		std::map<std::pair<x86_reg, int64_t>, uint64_t> stackValues;
		std::set<uint64_t> functionValues;
		uint64_t nextValue = 1;
		std::vector<int> slots;

		const auto valueOf = [&](const x86_reg reg)
		{
			auto [found, inserted] = registerValues.try_emplace(FullRegister(reg), nextValue);

			if (inserted)
				nextValue++;

			return found->second;
		};

		const auto overwrite = [&](const x86_reg reg) { registerValues[FullRegister(reg)] = nextValue++; };

		DisassembleRange(disassembler, process, start, end, [&](const cs_insn& instruction)
		{
			const auto& details = instruction.detail->x86;
			const auto id = static_cast<x86_insn>(instruction.id);

			if (TestsExecFlag(instruction, flagsOffset))
			{
				functionValues.insert(valueOf(details.operands[0].mem.base));
				return;
			}

			if (id == X86_INS_CALL)
			{
				const auto slot = VirtualSlot(details.operands[0]);

				if (slot && functionValues.contains(valueOf(X86_REG_RDX)))
					slots.push_back(*slot);

				for (const x86_reg reg : { X86_REG_RAX, X86_REG_RCX, X86_REG_RDX, X86_REG_R8, X86_REG_R9, X86_REG_R10, X86_REG_R11 })
					overwrite(reg);

				return;
			}

			const bool move = id == X86_INS_MOV && details.op_count == 2 && details.operands[0].size == sizeof(uint64_t);

			if (move && details.operands[0].type == X86_OP_MEM)
			{
				const auto& memory = details.operands[0].mem;
				const std::pair slot{ static_cast<x86_reg>(memory.base), memory.disp };

				if (details.operands[1].type == X86_OP_REG)
					stackValues[slot] = valueOf(details.operands[1].reg);
				else
					stackValues.erase(slot);

				return;
			}

			if (move && details.operands[0].type == X86_OP_REG)
			{
				const x86_reg destination = FullRegister(details.operands[0].reg);
				const cs_x86_op& source = details.operands[1];

				if (source.type == X86_OP_REG)
				{
					registerValues[destination] = valueOf(source.reg);
					return;
				}

				if (source.type == X86_OP_MEM)
				{
					if (const auto stored = stackValues.find({ static_cast<x86_reg>(source.mem.base), source.mem.disp }); stored != stackValues.end())
					{
						registerValues[destination] = stored->second;
						return;
					}
				}

				overwrite(destination);
				return;
			}

			cs_regs readRegisters{};
			cs_regs writtenRegisters{};
			uint8_t readCount = 0;
			uint8_t writtenCount = 0;

			if (cs_regs_access(disassembler, &instruction, readRegisters, &readCount, writtenRegisters, &writtenCount) != CS_ERR_OK)
				return;

			for (uint8_t written = 0; written < writtenCount; written++)
				overwrite(static_cast<x86_reg>(writtenRegisters[written]));
		});

		return slots;
	}

	bool CallsFollowingSlots(csh disassembler, const Process& process, const uint64_t function, const int index)
	{
		const int64_t callspaceOffset = static_cast<int64_t>(index + 1) * sizeof(uint64_t);
		const int64_t remoteCallOffset = static_cast<int64_t>(index + 2) * sizeof(uint64_t);

		bool callsCallspace = false;
		bool callsRemote = false;

		DisassembleRange(disassembler, process, function, function + processEventScanRange, [&](const cs_insn& instruction)
		{
			const auto id = static_cast<x86_insn>(instruction.id);
			const auto& operand = instruction.detail->x86.operands[0];

			if ((id != X86_INS_CALL && id != X86_INS_JMP) || !VirtualSlot(operand))
				return;

			callsCallspace = callsCallspace || operand.mem.disp == callspaceOffset;
			callsRemote = callsRemote || operand.mem.disp == remoteCallOffset;
		});

		return callsCallspace && callsRemote;
	}

	std::optional<int> FindIndexThroughCallByName(Engine& engine, const std::function<std::optional<uint64_t>(int)>& functionAt, const bool requireConfirmation)
	{
		const auto& process = engine.GetProcess();
		const int flagsOffset = engine.Offsets().function.functionFlags;

		const PatternScanner scanner(process, process.MainModule());

		const auto texts = FindWideText(process, badPropertyText);
		if (texts.empty())
			return std::nullopt;

		const auto loads = FindAddressLoads(scanner, texts);
		if (loads.empty())
			return std::nullopt;

		const auto ranges = scanner.ReadFunctionRanges();

		csh disassembler = 0;
		if (cs_open(CS_ARCH_X86, CS_MODE_64, &disassembler) != CS_ERR_OK)
			return std::nullopt;

		cs_option(disassembler, CS_OPT_DETAIL, CS_OPT_ON);

		std::optional<int> index;

		for (const uint64_t load : loads)
		{
			const auto range = std::ranges::find_if(ranges, [load](const PatternScanner::FunctionRange& candidate) { return load >= candidate.start && load < candidate.end; });

			const uint64_t start = range != ranges.end() ? range->start : load;
			const uint64_t end = std::max(range != ranges.end() ? range->end : load, load + unlistedFunctionRange);

			const auto executorSlots = flagsOffset >= 0 ? ExecutorCallSlots(disassembler, process, start, end, flagsOffset) : std::vector<int>{};

			const auto confirmed = [&](const int slot)
			{
				const auto function = functionAt(slot);
				return function && CallsFollowingSlots(disassembler, process, *function, slot);
			};

			const auto confirmedExecutor = std::ranges::find_if(executorSlots, confirmed);
			const auto listedExecutor = std::ranges::find_if(executorSlots, [&](const int slot) { return functionAt(slot).has_value(); });

			if (confirmedExecutor != executorSlots.end())
				index = *confirmedExecutor;
			else if (!requireConfirmation && listedExecutor != executorSlots.end())
				index = *listedExecutor;

			if (index)
			{
				Logger::Log(LogLevel::Info, "DETECTION", "ProcessEvent is at vtable index 0x%X, found through UObject::CallFunctionByNameWithArguments at 0x%llX", *index, static_cast<unsigned long long>(start));
				break;
			}
		}

		cs_close(&disassembler);

		return index;
	}

	bool HasFlagTest(const Process& process, const std::span<const uint8_t> code, const int flagsOffset, const uint32_t mask)
	{
		return process.IsArm64() ? Arm64Code::TestsMemberFlag(code, flagsOffset, mask) : HasFlagTest(code, flagsOffset, mask);
	}

	uint64_t ResolveJumpThunk(const Process& process, const uint64_t function)
	{
		if (process.IsArm64())
		{
			std::array<uint8_t, 5 * Arm64Code::instructionSize> thunk{};
			process.Read(function, thunk.data(), thunk.size());

			return Arm64Code::ResolveThunk(thunk, function, [&process](const uint64_t address) { return process.Read<uint64_t>(address); });
		}

		std::array<uint8_t, 5> jump{};
		process.Read(function, jump.data(), jump.size());

		if (jump[0] != 0xE9)
			return function;

		int32_t displacement = 0;
		std::memcpy(&displacement, jump.data() + 1, sizeof(displacement));

		return function + jump.size() + displacement;
	}

	std::optional<int> FindIndexWithHook(Engine& engine, const Decryption& decryption)
	{
		const auto& process = engine.GetProcess();

		const auto processEvent = OffsetFinder::FindWithHook(process, decryption, "ProcessEvent");
		if (!processEvent)
		{
			Logger::Log(LogLevel::Warning, "DETECTION", "%s", processEvent.error().c_str());
			return std::nullopt;
		}

		const auto object = engine.ObjectAt(0);
		if (!object)
			return std::nullopt;

		const auto vtable = process.Read<uint64_t>(object.Address());

		for (int index = 0; index < maximumVtableEntries; index++)
		{
			const auto entry = process.Read<uint64_t>(vtable + static_cast<uint64_t>(index) * sizeof(uint64_t));

			if (entry == *processEvent || (process.IsInsideGameModule(entry) && ResolveJumpThunk(process, entry) == *processEvent))
			{
				Logger::Log(LogLevel::Info, "DETECTION", "ProcessEvent is at vtable index 0x%X, found through Find[\"ProcessEvent\"]", index);
				return index;
			}
		}

		Logger::Log(LogLevel::Warning, "DETECTION", "The function from Find[\"ProcessEvent\"] isn't in the UObject vtable");
		return std::nullopt;
	}
}

std::optional<int> ProcessEventDetection::FindIndex(Engine& engine)
{
	if (const auto* decryption = engine.GetDecryption(); decryption && decryption->HasFindHook("ProcessEvent"))
		return FindIndexWithHook(engine, *decryption);

	const auto& process = engine.GetProcess();
	const int flagsOffset = engine.Offsets().function.functionFlags;

	const auto object = engine.ObjectAt(0);
	if (!object || flagsOffset < 0)
		return std::nullopt;

	const auto vtable = process.Read<uint64_t>(object.Address());

	std::array<uint64_t, maximumVtableEntries> entries{};
	process.Read(vtable, entries.data(), entries.size() * sizeof(uint64_t));

	std::array<uint8_t, functionScanRange> code{};

	for (int index = 0; index < maximumVtableEntries; index++)
	{
		if (!process.IsInsideGameModule(entries[index]))
			continue;

		const auto function = ResolveJumpThunk(process, entries[index]);

		process.Read(function, code.data(), code.size());

		const std::span<const uint8_t> functionCode(code);

		if (HasFlagTest(process, functionCode.first(nativeCheckRange), flagsOffset, nativeFlag) && HasFlagTest(process, functionCode, flagsOffset, hasOutParmsFlag))
		{
			Logger::Log(LogLevel::Info, "DETECTION", "ProcessEvent is at vtable index 0x%X, function at 0x%llX", index, static_cast<unsigned long long>(function));
			return index;
		}
	}

	const auto functionAt = [&engine](const int slot) { return FunctionAt(engine, slot); };

	if (process.IsArm64())
	{
		Logger::Log(LogLevel::Warning, "DETECTION", "Could not find the ProcessEvent vtable index. Set Engine.ProcessEventIndex in the engine config.");
		return std::nullopt;
	}

	if (const auto index = FindIndexThroughCallByName(engine, functionAt, true))
		return index;

	if (const auto index = FindIndexThroughCanJump(engine); index && FunctionAt(engine, *index))
		return index;

	if (const auto index = FindIndexThroughCallByName(engine, functionAt, false))
		return index;

	Logger::Log(LogLevel::Warning, "DETECTION", "Could not find the ProcessEvent vtable index. Set Engine.ProcessEventIndex in the engine config.");
	return std::nullopt;
}

std::optional<uint64_t> ProcessEventDetection::FunctionAt(Engine& engine, const int index)
{
	const auto& process = engine.GetProcess();

	const auto object = engine.ObjectAt(0);
	if (!object || index < 0 || index >= maximumVtableEntries)
		return std::nullopt;

	const auto vtable = process.Read<uint64_t>(object.Address());
	const auto entry = process.Read<uint64_t>(vtable + static_cast<uint64_t>(index) * sizeof(uint64_t));

	if (!process.IsInsideGameModule(entry))
		return std::nullopt;

	return ResolveJumpThunk(process, entry);
}
