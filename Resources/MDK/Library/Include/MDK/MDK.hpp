#pragma once

#include "MDK/Memory.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <vector>

class MDKHandler;

struct MDKMemberInfo
{
	int offset = 0;
	int size = 0;
	bool isBit = false;
	int bitField = 0;
	uint64_t (*decrypt)(uint64_t value, uint64_t address) = nullptr;
	int componentSize = 0;
	bool isArray = false;
	uint64_t (*decryptCount)(uint64_t value, uint64_t address) = nullptr;
	uint64_t (*decryptCapacity)(uint64_t value, uint64_t address) = nullptr;
};

class MDKBase
{
	friend MDKHandler;

	static inline constexpr uint64_t MDKClassSize = 0;

	struct MemoryBlock
	{
		std::vector<uint8_t> bytes;
		size_t lowerBound = 0;
		uint64_t lastFrame = 0;
	};

	std::shared_ptr<MemoryBlock> block;
	uint64_t basePointer = 0;
	uint64_t baseOffset = 0;

	[[nodiscard]] const uint8_t* MemberBytes(const MDKMemberInfo& member) const
	{
		if (!block || member.offset < 0 || member.size <= 0)
			return nullptr;

		const size_t begin = baseOffset + static_cast<size_t>(member.offset);

		if (begin + static_cast<size_t>(member.size) > block->bytes.size())
			return nullptr;

		return block->bytes.data() + begin;
	}

	[[nodiscard]] static bool HasComponentDecryption(const MDKMemberInfo& member) { return member.decrypt && member.componentSize > 0; }

	[[nodiscard]] std::vector<uint8_t> DecryptComponents(const MDKMemberInfo& member, const uint8_t* source) const
	{
		const auto memberSize = static_cast<size_t>(member.size);
		const auto componentSize = static_cast<size_t>(member.componentSize);
		const uint64_t memberAddress = Address() + static_cast<uint64_t>(member.offset);

		std::vector<uint8_t> bytes(source, source + memberSize);

		for (size_t offset = 0; offset + componentSize <= memberSize; offset += componentSize)
		{
			uint64_t component = 0;
			std::memcpy(&component, bytes.data() + offset, componentSize);

			component = member.decrypt(component, memberAddress + offset);
			std::memcpy(bytes.data() + offset, &component, componentSize);
		}

		return bytes;
	}

	[[nodiscard]] std::vector<uint8_t> DecryptArray(const MDKMemberInfo& member, const uint8_t* source) const
	{
		constexpr size_t countSize = sizeof(int32_t);

		const auto memberSize = static_cast<size_t>(member.size);
		const size_t pointerSize = memberSize - 2 * countSize;
		const uint64_t memberAddress = Address() + static_cast<uint64_t>(member.offset);

		std::vector<uint8_t> bytes(source, source + memberSize);

		const auto decryptPart = [&bytes, memberAddress](uint64_t (*decrypt)(uint64_t, uint64_t), const size_t offset, const size_t size)
		{
			if (!decrypt)
				return;

			uint64_t value = 0;
			std::memcpy(&value, bytes.data() + offset, size);

			value = decrypt(value, memberAddress + offset);
			std::memcpy(bytes.data() + offset, &value, size);
		};

		decryptPart(member.decrypt, 0, pointerSize);
		decryptPart(member.decryptCount, pointerSize, countSize);
		decryptPart(member.decryptCapacity, pointerSize + countSize, countSize);

		return bytes;
	}

public:
	[[nodiscard]] uint64_t Address() const { return basePointer + baseOffset; }

	[[nodiscard]] bool IsValid() const { return block != nullptr; }

	explicit operator bool() const { return IsValid(); }

	template <typename T>
	T Get(const MDKMemberInfo member) const
	{
		if constexpr (std::is_base_of_v<MDKBase, T>)
			return GetStruct<T>(member);
		else
		{
			static_assert(std::is_trivially_copyable_v<T>, "MDK members must be read into trivially copyable types");

			T value{};

			const uint8_t* source = MemberBytes(member);
			if (!source)
				return value;

			if (member.isBit)
			{
				const uint8_t bit = (source[0] >> member.bitField) & 1;
				std::memcpy(&value, &bit, 1);

				return value;
			}

			const size_t valueSize = std::min(sizeof(T), static_cast<size_t>(member.size));

			if (HasComponentDecryption(member))
			{
				const auto bytes = DecryptComponents(member, source);
				std::memcpy(&value, bytes.data(), valueSize);

				return value;
			}

			if (member.isArray)
			{
				const auto bytes = DecryptArray(member, source);
				std::memcpy(&value, bytes.data(), valueSize);

				return value;
			}

			if (member.decrypt && static_cast<size_t>(member.size) <= sizeof(uint64_t))
			{
				uint64_t raw = 0;
				std::memcpy(&raw, source, static_cast<size_t>(member.size));

				raw = member.decrypt(raw, Address() + static_cast<uint64_t>(member.offset));
				std::memcpy(&value, &raw, valueSize);

				return value;
			}

			std::memcpy(&value, source, valueSize);

			return value;
		}
	}

	template <typename T>
	T GetStruct(const MDKMemberInfo member) const
	{
		if constexpr (std::is_base_of_v<MDKBase, T>)
		{
			const uint8_t* source = MemberBytes(member);

			if (T::MDKClassSize != static_cast<uint64_t>(member.size) || !source)
				return T{};

			T structure;
			auto& structureBase = static_cast<MDKBase&>(structure);

			if (HasComponentDecryption(member))
			{
				structureBase.block = std::make_shared<MemoryBlock>(MemoryBlock{ DecryptComponents(member, source), 0, block->lastFrame });
				structureBase.basePointer = Address() + static_cast<uint64_t>(member.offset);

				return structure;
			}

			structureBase = *this;
			structureBase.baseOffset = baseOffset + static_cast<uint64_t>(member.offset);

			return structure;
		}
		else
			return Get<T>(member);
	}
};

#define OFFSET(Getter, ...)                     \
	(MDKMemberInfo* memberInfo = nullptr) const \
	{                                           \
		if (memberInfo)                         \
		{                                       \
			*memberInfo = __VA_ARGS__;          \
			return {};                          \
		}                                       \
		return Getter(__VA_ARGS__);             \
	}

#define SMember(...)      \
	template <typename T> \
	T

#define CMember(...)      \
	template <typename T> \
	T

#define EMember(...)      \
	template <typename T> \
	T

#define DMember(...) __VA_ARGS__

class MDKHandler
{
	using MemoryBlock = MDKBase::MemoryBlock;

	static constexpr uint64_t minimumAddress = 0x10000;

	static inline std::unordered_map<uint64_t, std::shared_ptr<MemoryBlock>> cache;
	static inline uint64_t currentFrame = 1;
	static inline uint64_t flushThreshold = 0;
	static inline int framesUntilFlush = 5;
	static inline int framesSinceFlush = 0;

	template <typename T, typename Lower>
	static bool Refresh(MemoryBlock& block, const uint64_t address)
	{
		const size_t upperBound = T::MDKClassSize;
		const size_t lowerBound = std::min<size_t>(Lower::MDKClassSize, upperBound);
		const bool sameFrame = block.lastFrame == currentFrame;

		if (block.bytes.size() < upperBound)
		{
			const size_t oldUpperBound = block.bytes.size();
			block.bytes.resize(upperBound);

			if (sameFrame && !Memory::Read(address + oldUpperBound, block.bytes.data() + oldUpperBound, upperBound - oldUpperBound))
				return false;
		}

		if (lowerBound < block.lowerBound)
		{
			if (sameFrame && !Memory::Read(address + lowerBound, block.bytes.data() + lowerBound, block.lowerBound - lowerBound))
				return false;

			block.lowerBound = lowerBound;
		}

		if (sameFrame)
			return true;

		block.lastFrame = currentFrame;

		const size_t validSize = block.bytes.size() - block.lowerBound;

		return Memory::Read(address + block.lowerBound, block.bytes.data() + block.lowerBound, validSize);
	}

	template <typename T>
	static T Bind(std::shared_ptr<MemoryBlock> block, const uint64_t address, const uint64_t offset = 0)
	{
		T object;
		auto& objectBase = static_cast<MDKBase&>(object);

		objectBase.block = std::move(block);
		objectBase.basePointer = address;
		objectBase.baseOffset = offset;

		return object;
	}

	template <typename T, typename Value>
	static bool StoreMember(const T& instance, const MDKMemberInfo& member, Value& value, uint8_t& bitByte, const void*& source)
	{
		const auto& base = static_cast<const MDKBase&>(instance);

		source = &value;

		if (!member.isBit)
			return true;

		const uint8_t* cached = base.MemberBytes(member);

		if (cached)
			bitByte = *cached;
		else if (!Memory::Read(base.Address() + member.offset, &bitByte, 1))
			return false;

		if (static_cast<bool>(value))
			bitByte |= static_cast<uint8_t>(1 << member.bitField);
		else
			bitByte &= static_cast<uint8_t>(~(1 << member.bitField));

		source = &bitByte;
		return true;
	}

	template <typename T>
	static void UpdateCachedMember(const T& instance, const MDKMemberInfo& member, const void* source, const size_t size)
	{
		const auto& base = static_cast<const MDKBase&>(instance);

		if (!base.MemberBytes(member))
			return;

		std::memcpy(base.block->bytes.data() + base.baseOffset + member.offset, source, size);
	}

public:
	template <typename T>
	static constexpr uint64_t ClassSize()
	{
		return T::MDKClassSize;
	}

	static void NewFrame();

	static void SetFlushInterval(int frames);

	static void ClearCache();

	[[nodiscard]] static size_t CacheSize();

	template <typename T, typename Lower = MDKBase>
	static T Get(const uint64_t address, const bool useCache = true)
	{
		static_assert(std::is_base_of_v<MDKBase, T>, "MDKHandler::Get needs an MDK class or struct");

		if (address < minimumAddress)
			return T{};

		std::shared_ptr<MemoryBlock> block;

		if (useCache)
		{
			auto& cached = cache[address];

			if (!cached)
				cached = std::make_shared<MemoryBlock>(MemoryBlock{ {}, std::min<size_t>(Lower::MDKClassSize, T::MDKClassSize), 0 });

			block = cached;
		}
		else
			block = std::make_shared<MemoryBlock>(MemoryBlock{ {}, std::min<size_t>(Lower::MDKClassSize, T::MDKClassSize), 0 });

		if (!Refresh<T, Lower>(*block, address))
		{
			if (useCache)
				cache.erase(address);

			return T{};
		}

		return Bind<T>(std::move(block), address);
	}

	template <typename T, typename Lower = MDKBase>
	static T Get(const void* address, const bool useCache = true)
	{
		return Get<T, Lower>(reinterpret_cast<uint64_t>(address), useCache);
	}

	template <typename Class>
	static MDKMemberInfo GetOffset(MDKBase (Class::*member)(MDKMemberInfo*) const)
	{
		MDKMemberInfo info{};
		const Class instance{};

		(instance.*member)(&info);

		return info;
	}

	template <typename Class, typename T>
	static MDKMemberInfo GetOffset(T (Class::*member)(MDKMemberInfo*) const)
	{
		MDKMemberInfo info{};
		const Class instance{};

		(instance.*member)(&info);

		return info;
	}

	template <typename Class, typename T>
	static T ReadSingle(const uint64_t address, T (Class::*member)(MDKMemberInfo*) const)
	{
		const MDKMemberInfo info = GetOffset<Class, T>(member);

		if (address < minimumAddress || info.size <= 0)
			return T{};

		if constexpr (std::is_base_of_v<MDKBase, T>)
		{
			if (T::MDKClassSize != static_cast<uint64_t>(info.size))
				return T{};

			return Get<T>(address + info.offset, false);
		}
		else
		{
			if (sizeof(T) != static_cast<size_t>(info.size))
				return T{};

			T value = Memory::Read<T>(address + info.offset);

			if (info.isBit)
			{
				uint8_t bit = 0;
				std::memcpy(&bit, &value, 1);

				bit = (bit >> info.bitField) & 1;
				std::memcpy(&value, &bit, 1);
			}

			return value;
		}
	}

	template <typename Class, typename T>
	static T ReadSingle(const void* address, T (Class::*member)(MDKMemberInfo*) const)
	{
		return ReadSingle<Class, T>(reinterpret_cast<uint64_t>(address), member);
	}

	template <typename Class, typename T>
	static bool Write(const Class& instance, T (Class::*member)(MDKMemberInfo*) const, T value)
	{
		static_assert(std::is_trivially_copyable_v<T>, "MDKHandler::Write needs a trivially copyable type");

		const auto& base = static_cast<const MDKBase&>(instance);
		if (!base.IsValid())
			return false;

		const MDKMemberInfo info = GetOffset<Class, T>(member);

		uint8_t bitByte = 0;
		const void* source = nullptr;

		if (!StoreMember(instance, info, value, bitByte, source))
			return false;

		const size_t size = info.isBit ? 1 : sizeof(T);

		if (!Memory::Write(base.Address() + info.offset, source, size))
			return false;

		UpdateCachedMember(instance, info, source, size);

		return true;
	}

	template <typename Class, typename T>
	static bool WriteSilent(const Class& instance, T (Class::*member)(MDKMemberInfo*) const, T value)
	{
		static_assert(std::is_trivially_copyable_v<T>, "MDKHandler::WriteSilent needs a trivially copyable type");

		const auto& base = static_cast<const MDKBase&>(instance);
		if (!base.IsValid())
			return false;

		const MDKMemberInfo info = GetOffset<Class, T>(member);

		uint8_t bitByte = 0;
		const void* source = nullptr;

		if (!StoreMember(instance, info, value, bitByte, source))
			return false;

		UpdateCachedMember(instance, info, source, info.isBit ? 1 : sizeof(T));

		return true;
	}

	template <typename Class>
	static bool WriteBulk(const Class& instance)
	{
		const auto& base = static_cast<const MDKBase&>(instance);

		if (!base.IsValid() || base.baseOffset + Class::MDKClassSize > base.block->bytes.size())
			return false;

		return Memory::Write(base.Address(), base.block->bytes.data() + base.baseOffset, Class::MDKClassSize);
	}

	template <typename T>
	static T DataCast(const MDKBase& base)
	{
		static_assert(std::is_trivially_copyable_v<T>, "MDKHandler::DataCast needs a trivially copyable type");

		T value{};

		if (!base.IsValid() || base.baseOffset + sizeof(T) > base.block->bytes.size())
			return value;

		std::memcpy(&value, base.block->bytes.data() + base.baseOffset, sizeof(T));

		return value;
	}
};
