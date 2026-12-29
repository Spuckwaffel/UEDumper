#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace Arm64Code
{
	constexpr size_t instructionSize = 4;
	constexpr uint32_t registerCount = 32;
	constexpr uint32_t zeroRegister = 31;
	constexpr uint32_t lastArgumentRegister = 7;
	constexpr uint32_t lastTemporaryRegister = 18;
	constexpr uint32_t linkRegister = 30;

	inline uint32_t InstructionAt(const std::span<const uint8_t> code, const size_t offset)
	{
		uint32_t instruction = 0;
		std::memcpy(&instruction, code.data() + offset, sizeof(instruction));

		return instruction;
	}

	constexpr uint32_t Field(const uint32_t instruction, const int firstBit, const int bitCount)
	{
		return (instruction >> firstBit) & ((1u << bitCount) - 1);
	}

	constexpr int64_t SignExtend(const uint64_t value, const int bitCount)
	{
		const uint64_t signBit = uint64_t{ 1 } << (bitCount - 1);

		return static_cast<int64_t>((value ^ signBit) - signBit);
	}

	constexpr uint32_t Destination(const uint32_t instruction)
	{
		return Field(instruction, 0, 5);
	}

	constexpr uint32_t BaseRegister(const uint32_t instruction)
	{
		return Field(instruction, 5, 5);
	}

	constexpr bool IsLinkedBranch(const uint32_t instruction)
	{
		return (instruction & 0xFC000000) == 0x94000000;
	}

	constexpr bool IsBranch(const uint32_t instruction)
	{
		return (instruction & 0xFC000000) == 0x14000000;
	}

	constexpr bool IsRegisterCall(const uint32_t instruction)
	{
		return (instruction & 0xFFFFFC1F) == 0xD63F0000;
	}

	constexpr bool IsRegisterJump(const uint32_t instruction)
	{
		return (instruction & 0xFFFFFC1F) == 0xD61F0000;
	}

	constexpr bool IsReturn(const uint32_t instruction)
	{
		return (instruction & 0xFFFFFC1F) == 0xD65F0000;
	}

	constexpr bool IsRegisterMove(const uint32_t instruction)
	{
		return (instruction & 0x7FE0FFE0) == 0x2A0003E0;
	}

	constexpr bool IsDataProcessing(const uint32_t instruction)
	{
		return (instruction & 0x1C000000) == 0x10000000 || (instruction & 0x0E000000) == 0x0A000000;
	}

	constexpr std::optional<uint64_t> BranchTarget(const uint32_t instruction, const uint64_t address)
	{
		if (!IsBranch(instruction) && !IsLinkedBranch(instruction))
			return std::nullopt;

		return address + static_cast<uint64_t>(SignExtend(Field(instruction, 0, 26), 26) * 4);
	}

	constexpr std::optional<uint64_t> PageAddress(const uint32_t instruction, const uint64_t address)
	{
		if ((instruction & 0x9F000000) != 0x90000000)
			return std::nullopt;

		const uint64_t pageCount = (static_cast<uint64_t>(Field(instruction, 5, 19)) << 2) | Field(instruction, 29, 2);

		return (address & ~uint64_t{ 0xFFF }) + static_cast<uint64_t>(SignExtend(pageCount, 21) * 0x1000);
	}

	struct MemoryAccess
	{
		uint32_t transferRegister = 0;
		uint32_t baseRegister = 0;
		int64_t offset = 0;
		int size = 0;
		bool load = false;
		bool vector = false;
		bool writeback = false;
		std::optional<uint32_t> secondRegister{};
	};

	constexpr std::optional<MemoryAccess> DecodeMemoryAccess(const uint32_t instruction)
	{
		const bool vector = Field(instruction, 26, 1) != 0;
		const uint32_t sizeField = Field(instruction, 30, 2);
		const uint32_t operation = Field(instruction, 22, 2);

		MemoryAccess access{ .transferRegister = Destination(instruction), .baseRegister = BaseRegister(instruction), .vector = vector };

		if ((instruction & 0x3A000000) == 0x28000000)
		{
			const int scale = vector ? 2 + static_cast<int>(sizeField) : (sizeField & 2 ? 3 : 2);

			access.offset = SignExtend(Field(instruction, 15, 7), 7) * (int64_t{ 1 } << scale);
			access.size = 1 << scale;
			access.load = Field(instruction, 22, 1) != 0;
			access.writeback = Field(instruction, 23, 1) != 0;
			access.secondRegister = Field(instruction, 10, 5);

			return access;
		}

		if ((instruction & 0x3A000000) != 0x38000000)
			return std::nullopt;

		const int scale = vector && (operation & 2) ? 4 : static_cast<int>(sizeField);

		access.size = 1 << scale;
		access.load = vector ? (operation & 1) != 0 : operation != 0;

		if (Field(instruction, 24, 1) != 0)
		{
			access.offset = static_cast<int64_t>(Field(instruction, 10, 12)) << scale;
			return access;
		}

		if (Field(instruction, 21, 1) != 0)
		{
			access.size = 0;
			return access;
		}

		access.offset = SignExtend(Field(instruction, 12, 9), 9);
		access.writeback = (Field(instruction, 10, 2) & 1) != 0;

		return access;
	}

	template <typename ReadConstant, typename Visit>
	void ForEachAddressReference(const std::span<const uint8_t> code, const uint64_t codeStart, const size_t begin, const size_t end, ReadConstant&& readConstant, Visit&& visit)
	{
		std::array<uint64_t, registerCount> addresses{};

		const size_t limit = std::min(end, code.size());

		for (size_t offset = (begin + instructionSize - 1) & ~(instructionSize - 1); offset + instructionSize <= limit; offset += instructionSize)
		{
			const uint32_t instruction = InstructionAt(code, offset);
			const uint64_t address = codeStart + offset;
			const uint32_t destination = Destination(instruction);
			const uint64_t baseAddress = addresses[BaseRegister(instruction)];

			if (const auto page = PageAddress(instruction, address))
			{
				addresses[destination] = *page;
			}
			else if ((instruction & 0x9F000000) == 0x10000000)
			{
				const uint64_t distance = (static_cast<uint64_t>(Field(instruction, 5, 19)) << 2) | Field(instruction, 29, 2);

				addresses[destination] = address + static_cast<uint64_t>(SignExtend(distance, 21));
				visit(address, addresses[destination]);
			}
			else if ((instruction & 0xFF800000) == 0x91000000)
			{
				const uint64_t immediate = static_cast<uint64_t>(Field(instruction, 10, 12)) << (Field(instruction, 22, 1) ? 12 : 0);

				addresses[destination] = baseAddress ? baseAddress + immediate : 0;

				if (baseAddress)
					visit(address, addresses[destination]);
			}
			else if (const auto access = DecodeMemoryAccess(instruction))
			{
				const uint64_t target = baseAddress && access->size && !access->writeback ? baseAddress + static_cast<uint64_t>(access->offset) : 0;

				if (target)
					visit(address, target);

				if (access->writeback)
					addresses[access->baseRegister] = 0;

				if (access->load && !access->vector)
				{
					const bool loadsPointer = target && access->size == sizeof(uint64_t) && !access->secondRegister;
					const uint64_t constant = loadsPointer ? readConstant(target) : 0;

					addresses[access->transferRegister] = constant;

					if (access->secondRegister)
						addresses[*access->secondRegister] = 0;

					if (constant)
						visit(address, constant);
				}
			}
			else if (IsLinkedBranch(instruction) || IsRegisterCall(instruction))
			{
				std::fill_n(addresses.begin(), lastTemporaryRegister + 1, 0);
				addresses[linkRegister] = 0;
			}
			else if (IsBranch(instruction) || IsRegisterJump(instruction) || IsReturn(instruction))
			{
				std::fill_n(addresses.begin(), lastArgumentRegister + 1, 0);
			}
			else if (IsRegisterMove(instruction))
			{
				addresses[destination] = addresses[Field(instruction, 16, 5)];
			}
			else if (IsDataProcessing(instruction))
			{
				addresses[destination] = 0;
			}

			addresses[zeroRegister] = 0;
		}
	}

	constexpr uint32_t DecodeBitMask(const uint32_t instruction)
	{
		const uint32_t rotation = Field(instruction, 16, 6);
		const uint32_t lengthField = Field(instruction, 10, 6);
		const uint32_t combined = ~lengthField & 0x3F;

		if (combined == 0)
			return 0;

		const int elementSize = 1 << (std::bit_width(combined) - 1);
		const uint32_t ones = (lengthField & (elementSize - 1)) + 1;
		const uint64_t elementMask = (uint64_t{ 1 } << elementSize) - 1;

		uint64_t element = (uint64_t{ 1 } << ones) - 1;
		const int elementRotation = static_cast<int>(rotation & (elementSize - 1));

		element = ((element >> elementRotation) | (element << (elementSize - elementRotation))) & elementMask;

		for (int filled = elementSize; filled < 32; filled *= 2)
			element |= element << filled;

		return static_cast<uint32_t>(element);
	}

	inline bool TestsMemberFlag(const std::span<const uint8_t> code, const int memberOffset, const uint32_t mask)
	{
		constexpr int notLoaded = -1;

		const int flagBit = std::countr_zero(mask);

		std::array<int, registerCount> loadedOffsets{};
		loadedOffsets.fill(notLoaded);

		for (size_t offset = 0; offset + instructionSize <= code.size(); offset += instructionSize)
		{
			const uint32_t instruction = InstructionAt(code, offset);
			const uint32_t destination = Destination(instruction);

			const auto testedBit = [&](const uint32_t loadedRegister, const int registerBit) { return loadedOffsets[loadedRegister] != notLoaded && (loadedOffsets[loadedRegister] - memberOffset) * 8 + registerBit == flagBit; };

			if ((instruction & 0x7E000000) == 0x36000000)
			{
				const int registerBit = static_cast<int>((Field(instruction, 31, 1) << 5) | Field(instruction, 19, 5));

				if (testedBit(destination, registerBit))
					return true;
			}
			else if (const auto access = DecodeMemoryAccess(instruction))
			{
				if (!access->load || access->vector)
					continue;

				const bool coversMember = access->size && !access->writeback && !access->secondRegister && access->offset >= memberOffset && access->offset < memberOffset + static_cast<int>(sizeof(mask));

				loadedOffsets[access->transferRegister] = coversMember ? static_cast<int>(access->offset) : notLoaded;

				if (access->secondRegister)
					loadedOffsets[*access->secondRegister] = notLoaded;
			}
			else if ((instruction & 0x5F800000) == 0x12000000)
			{
				const uint32_t testedMask = DecodeBitMask(instruction);

				if (std::has_single_bit(testedMask) && testedBit(BaseRegister(instruction), std::countr_zero(testedMask)))
					return true;

				loadedOffsets[destination] = notLoaded;
			}
			else if (IsLinkedBranch(instruction) || IsRegisterCall(instruction))
			{
				std::fill_n(loadedOffsets.begin(), lastTemporaryRegister + 1, notLoaded);
			}
			else if (IsRegisterMove(instruction))
			{
				loadedOffsets[destination] = loadedOffsets[Field(instruction, 16, 5)];
			}
			else if (IsDataProcessing(instruction))
			{
				loadedOffsets[destination] = notLoaded;
			}

			loadedOffsets[zeroRegister] = notLoaded;
		}

		return false;
	}

	template <typename ReadPointer>
	uint64_t ResolveThunk(const std::span<const uint8_t> code, const uint64_t address, ReadPointer&& readPointer)
	{
		constexpr uint32_t branchTargetMarker = 0xD503245F;

		size_t offset = 0;

		if (code.size() >= instructionSize && InstructionAt(code, 0) == branchTargetMarker)
			offset += instructionSize;

		if (offset + instructionSize > code.size())
			return address;

		const uint32_t first = InstructionAt(code, offset);

		if (IsBranch(first))
			return *BranchTarget(first, address + offset);

		const auto page = PageAddress(first, address + offset);

		if (!page || offset + 4 * instructionSize > code.size())
			return address;

		const uint32_t load = InstructionAt(code, offset + instructionSize);
		const auto access = DecodeMemoryAccess(load);
		const bool loadsTarget = access && access->load && access->size == sizeof(uint64_t) && access->baseRegister == Destination(first);

		for (size_t jumpOffset = offset + 2 * instructionSize; loadsTarget && jumpOffset < offset + 4 * instructionSize; jumpOffset += instructionSize)
		{
			const uint32_t jump = InstructionAt(code, jumpOffset);

			if (IsRegisterJump(jump) && BaseRegister(jump) == access->transferRegister)
				return readPointer(*page + static_cast<uint64_t>(access->offset));
		}

		return address;
	}
}
