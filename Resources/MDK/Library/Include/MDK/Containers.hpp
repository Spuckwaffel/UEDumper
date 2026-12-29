#pragma once

#include "MDK/ContainerLayout.hpp"
#include "MDK/MDK.hpp"
#include "MDK/Memory.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace ContainerDetail
{
	constexpr int32_t maximumElements = 0x1000000;

	template <typename T>
	constexpr size_t ElementStride()
	{
		if constexpr (std::is_base_of_v<MDKBase, T>)
			return MDKHandler::ClassSize<T>();
		else
			return sizeof(T);
	}

	template <typename T>
	T ReadElement(const uint64_t address)
	{
		if constexpr (std::is_base_of_v<MDKBase, T>)
			return MDKHandler::Get<T>(address, false);
		else
			return Memory::Read<T>(address);
	}

	template <typename Callback, typename Element>
	void Invoke(Callback& callback, const Element& element, const int32_t index)
	{
		if constexpr (std::is_invocable_v<Callback&, const Element&, int32_t>)
			callback(element, index);
		else
			callback(element);
	}

	template <int32_t Size, uint32_t Alignment>
	struct AlignedBytes
	{
		alignas(Alignment) uint8_t bytes[Size];
	};

	template <uint32_t InlineCount, typename T>
	struct InlineAllocation
	{
		AlignedBytes<sizeof(T), alignof(T)> inlineData[InlineCount];
		uint64_t secondaryData;
	};

	template <typename T>
	union SparseElementOrFreeLink
	{
		AlignedBytes<sizeof(T), alignof(T)> element;

		struct
		{
			int32_t previousFreeIndex;
			int32_t nextFreeIndex;
		} link;
	};

	template <typename T>
	struct SetElement
	{
		T value;
		int32_t hashNextId;
		int32_t hashIndex;
	};

	inline void AppendUtf8(std::string& text, const uint32_t codePoint)
	{
		if (codePoint < 0x80)
			text.push_back(static_cast<char>(codePoint));
		else if (codePoint < 0x800)
		{
			text.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
			text.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
		}
		else if (codePoint < 0x10000)
		{
			text.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
			text.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
			text.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
		}
		else
		{
			text.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
			text.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
			text.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
			text.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
		}
	}
}

template <typename T>
class TArray
{
public:
	using ElementType = T;

	TArray() = default;

	explicit TArray(const uint64_t address)
	{
		if (address)
			Memory::Read(address, this, sizeof(TArray));
	}

	[[nodiscard]] int32_t Num() const { return count; }

	[[nodiscard]] int32_t Max() const { return max; }

	[[nodiscard]] uint64_t DataAddress() const { return data; }

	[[nodiscard]] bool IsValid() const { return data && count > 0 && count <= max && max <= ContainerDetail::maximumElements; }

	[[nodiscard]] bool IsValidIndex(const int32_t index) const { return IsValid() && index >= 0 && index < count; }

	[[nodiscard]] uint64_t ElementAddress(const int32_t index) const { return data + static_cast<uint64_t>(index) * ContainerDetail::ElementStride<T>(); }

	[[nodiscard]] T Get(const int32_t index) const
	{
		if (!IsValidIndex(index))
			return T{};

		return ContainerDetail::ReadElement<T>(ElementAddress(index));
	}

	T operator[](const int32_t index) const { return Get(index); }

	[[nodiscard]] std::vector<T> ReadRange(const int32_t first, const int32_t elementCount) const
	{
		if (!IsValidIndex(first) || elementCount <= 0 || first + elementCount > count)
			return {};

		if constexpr (std::is_base_of_v<MDKBase, T>)
		{
			std::vector<T> elements;
			elements.reserve(static_cast<size_t>(elementCount));

			for (int32_t index = first; index < first + elementCount; index++)
				elements.push_back(ContainerDetail::ReadElement<T>(ElementAddress(index)));

			return elements;
		}
		else
			return Memory::ReadArray<T>(ElementAddress(first), static_cast<size_t>(elementCount));
	}

	[[nodiscard]] std::vector<T> ReadAll() const
	{
		if (!IsValid())
			return {};

		return ReadRange(0, count);
	}

	template <typename Callback>
	void ForEach(Callback&& callback, const int32_t batchSize = 64) const
	{
		if (!IsValid())
			return;

		for (int32_t first = 0; first < count; first += batchSize)
		{
			const auto batch = ReadRange(first, std::min(batchSize, count - first));

			for (int32_t offset = 0; offset < static_cast<int32_t>(batch.size()); offset++)
				ContainerDetail::Invoke(callback, batch[static_cast<size_t>(offset)], first + offset);
		}
	}

protected:
	uint64_t data = 0;
	int32_t count = 0;
	int32_t max = 0;
};

class FString : public TArray<char16_t>
{
public:
	using TArray::TArray;

	[[nodiscard]] std::u16string ToU16String() const
	{
		auto characters = ReadAll();

		while (!characters.empty() && characters.back() == u'\0')
			characters.pop_back();

		return { characters.begin(), characters.end() };
	}

	[[nodiscard]] std::string ToString() const { return ToUtf8(ToU16String()); }

	[[nodiscard]] std::string ToString(uint64_t (*decryptCharacter)(uint64_t character, uint64_t position)) const
	{
		auto characters = ToU16String();
		characters.resize(std::min(characters.size(), characters.find(u'\0')));

		for (size_t position = 0; position < characters.size(); position++)
			characters[position] = static_cast<char16_t>(decryptCharacter(characters[position], position));

		return ToUtf8(characters);
	}

private:
	[[nodiscard]] static std::string ToUtf8(const std::u16string& characters)
	{
		std::string text;
		text.reserve(characters.size());

		for (size_t index = 0; index < characters.size(); index++)
		{
			uint32_t codePoint = characters[index];

			const bool isHighSurrogate = codePoint >= 0xD800 && codePoint <= 0xDBFF;

			if (isHighSurrogate && index + 1 < characters.size() && characters[index + 1] >= 0xDC00 && characters[index + 1] <= 0xDFFF)
			{
				codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (characters[index + 1] - 0xDC00);
				index++;
			}

			ContainerDetail::AppendUtf8(text, codePoint);
		}

		return text;
	}
};

template <typename KeyType, typename ValueType>
class TPair
{
public:
	KeyType key{};
	ValueType value{};

	[[nodiscard]] const KeyType& Key() const { return key; }

	[[nodiscard]] const ValueType& Value() const { return value; }
};

template <typename T>
class TSharedPtr
{
public:
	[[nodiscard]] uint64_t Address() const { return object; }

	[[nodiscard]] uint64_t ReferenceController() const { return referenceController; }

	[[nodiscard]] bool IsValid() const { return object != 0; }

	explicit operator bool() const { return IsValid(); }

	[[nodiscard]] T Read() const
	{
		if (!IsValid())
			return T{};

		return ContainerDetail::ReadElement<T>(object);
	}

private:
	uint64_t object = 0;
	uint64_t referenceController = 0;
};

class FBitArray
{
public:
	[[nodiscard]] int32_t Num() const { return numBits; }

	[[nodiscard]] int32_t Max() const { return maxBits; }

	[[nodiscard]] std::vector<uint32_t> ReadWords() const
	{
		if (numBits <= 0 || numBits > ContainerDetail::maximumElements)
			return {};

		const size_t wordCount = (static_cast<size_t>(numBits) + bitsPerWord - 1) / bitsPerWord;

		if (allocation.secondaryData)
			return Memory::ReadArray<uint32_t>(allocation.secondaryData, wordCount);

		std::vector<uint32_t> words(std::min(wordCount, inlineWordCount));
		std::memcpy(words.data(), allocation.inlineData, words.size() * sizeof(uint32_t));

		return words;
	}

	[[nodiscard]] static bool IsSet(const std::vector<uint32_t>& words, const int32_t index)
	{
		const auto wordIndex = static_cast<size_t>(index) / bitsPerWord;

		if (index < 0 || wordIndex >= words.size())
			return false;

		return (words[wordIndex] >> (index % bitsPerWord)) & 1;
	}

	[[nodiscard]] bool IsSet(const int32_t index) const { return IsSet(ReadWords(), index); }

private:
	static constexpr size_t bitsPerWord = 32;
	static constexpr size_t inlineWordCount = 4;

	ContainerDetail::InlineAllocation<inlineWordCount, uint32_t> allocation{};
	int32_t numBits = 0;
	int32_t maxBits = 0;
};

template <typename T>
class TSparseArray
{
	static_assert(std::is_trivially_copyable_v<T>, "TSparseArray, TSet and TMap elements must be trivially copyable");

public:
	[[nodiscard]] int32_t NumAllocated() const { return data.Num(); }

	[[nodiscard]] int32_t Num() const { return NumAllocated() - numFreeIndices; }

	[[nodiscard]] int32_t Max() const { return data.Max(); }

	[[nodiscard]] bool IsValid() const { return data.IsValid() && numFreeIndices >= 0 && numFreeIndices <= data.Num(); }

	[[nodiscard]] bool IsValidIndex(const int32_t index) const
	{
		if (!data.IsValidIndex(index))
			return false;

		return numFreeIndices == 0 || allocationFlags.IsSet(index);
	}

	[[nodiscard]] T Get(const int32_t index) const
	{
		if (!IsValidIndex(index))
			return T{};

		return Memory::Read<T>(data.ElementAddress(index));
	}

	T operator[](const int32_t index) const { return Get(index); }

	[[nodiscard]] std::vector<T> ReadAll() const
	{
		if (!IsValid())
			return {};

		const auto slots = data.ReadAll();
		const auto words = numFreeIndices == 0 ? std::vector<uint32_t>() : allocationFlags.ReadWords();

		std::vector<T> elements;
		elements.reserve(static_cast<size_t>(Num()));

		for (int32_t index = 0; index < static_cast<int32_t>(slots.size()); index++)
		{
			if (numFreeIndices != 0 && !FBitArray::IsSet(words, index))
				continue;

			T element{};
			std::memcpy(static_cast<void*>(&element), &slots[static_cast<size_t>(index)].element, sizeof(T));

			elements.push_back(element);
		}

		return elements;
	}

	template <typename Callback>
	void ForEach(Callback&& callback) const
	{
		const auto elements = ReadAll();

		for (int32_t index = 0; index < static_cast<int32_t>(elements.size()); index++)
			ContainerDetail::Invoke(callback, elements[static_cast<size_t>(index)], index);
	}

private:
	TArray<ContainerDetail::SparseElementOrFreeLink<T>> data;
	FBitArray allocationFlags;
	int32_t firstFreeIndex = -1;
	int32_t numFreeIndices = 0;
};

namespace ContainerDetail
{
	template <typename T>
	class SparseSetStorage
	{
	public:
		[[nodiscard]] int32_t NumAllocated() const { return elements.NumAllocated(); }

		[[nodiscard]] int32_t Num() const { return elements.Num(); }

		[[nodiscard]] int32_t Max() const { return elements.Max(); }

		[[nodiscard]] bool IsValid() const { return elements.IsValid(); }

		[[nodiscard]] bool IsValidIndex(const int32_t index) const { return elements.IsValidIndex(index); }

		[[nodiscard]] T Get(const int32_t index) const { return elements.Get(index).value; }

		[[nodiscard]] std::vector<T> ReadAll() const
		{
			const auto setElements = elements.ReadAll();

			std::vector<T> values;
			values.reserve(setElements.size());

			for (const auto& setElement : setElements)
				values.push_back(setElement.value);

			return values;
		}

	private:
		TSparseArray<SetElement<T>> elements;
		InlineAllocation<1, int32_t> hash{};
		int32_t hashSize = 0;
	};

	template <typename T>
	class CompactSetStorage
	{
	public:
		[[nodiscard]] int32_t NumAllocated() const { return elements.Num(); }

		[[nodiscard]] int32_t Num() const { return elements.Num(); }

		[[nodiscard]] int32_t Max() const { return elements.Max(); }

		[[nodiscard]] bool IsValid() const { return elements.IsValid(); }

		[[nodiscard]] bool IsValidIndex(const int32_t index) const { return elements.IsValidIndex(index); }

		[[nodiscard]] T Get(const int32_t index) const { return elements.Get(index); }

		[[nodiscard]] std::vector<T> ReadAll() const { return elements.ReadAll(); }

	private:
		TArray<T> elements;
	};

	template <typename T>
	using SetStorage = std::conditional_t<compactSets, CompactSetStorage<T>, SparseSetStorage<T>>;
}

template <typename T>
class TSet
{
public:
	[[nodiscard]] int32_t NumAllocated() const { return elements.NumAllocated(); }

	[[nodiscard]] int32_t Num() const { return elements.Num(); }

	[[nodiscard]] int32_t Max() const { return elements.Max(); }

	[[nodiscard]] bool IsValid() const { return elements.IsValid(); }

	[[nodiscard]] bool IsValidIndex(const int32_t index) const { return elements.IsValidIndex(index); }

	[[nodiscard]] T Get(const int32_t index) const { return elements.Get(index); }

	T operator[](const int32_t index) const { return Get(index); }

	[[nodiscard]] std::vector<T> ReadAll() const { return elements.ReadAll(); }

	template <typename Callback>
	void ForEach(Callback&& callback) const
	{
		const auto values = ReadAll();

		for (int32_t index = 0; index < static_cast<int32_t>(values.size()); index++)
			ContainerDetail::Invoke(callback, values[static_cast<size_t>(index)], index);
	}

private:
	ContainerDetail::SetStorage<T> elements;
};

template <typename KeyType, typename ValueType>
class TMap
{
public:
	using ElementType = TPair<KeyType, ValueType>;

	TMap() = default;

	explicit TMap(const uint64_t address)
	{
		if (address)
			Memory::Read(address, this, sizeof(TMap));
	}

	[[nodiscard]] int32_t NumAllocated() const { return elements.NumAllocated(); }

	[[nodiscard]] int32_t Num() const { return elements.Num(); }

	[[nodiscard]] int32_t Max() const { return elements.Max(); }

	[[nodiscard]] bool IsValid() const { return elements.IsValid(); }

	[[nodiscard]] bool IsValidIndex(const int32_t index) const { return elements.IsValidIndex(index); }

	[[nodiscard]] ElementType Get(const int32_t index) const { return elements.Get(index); }

	ElementType operator[](const int32_t index) const { return Get(index); }

	[[nodiscard]] std::vector<ElementType> ReadAll() const { return elements.ReadAll(); }

	template <typename Compare>
	[[nodiscard]] std::optional<ValueType> Find(const KeyType& key, Compare&& compare) const
	{
		for (const auto& pair : ReadAll())
		{
			if (compare(pair.key, key))
				return pair.value;
		}

		return std::nullopt;
	}

	[[nodiscard]] std::optional<ValueType> Find(const KeyType& key) const
	{
		return Find(key, [](const KeyType& left, const KeyType& right)
		            { return std::memcmp(&left, &right, sizeof(KeyType)) == 0; });
	}

	template <typename Callback>
	void ForEach(Callback&& callback) const
	{
		const auto pairs = ReadAll();

		for (int32_t index = 0; index < static_cast<int32_t>(pairs.size()); index++)
		{
			const auto& pair = pairs[static_cast<size_t>(index)];

			if constexpr (std::is_invocable_v<Callback&, const KeyType&, const ValueType&, int32_t>)
				callback(pair.key, pair.value, index);
			else if constexpr (std::is_invocable_v<Callback&, const KeyType&, const ValueType&>)
				callback(pair.key, pair.value);
			else
				ContainerDetail::Invoke(callback, pair, index);
		}
	}

private:
	TSet<ElementType> elements;
};

static_assert(sizeof(TArray<int32_t>) == 0x10);
static_assert(sizeof(FString) == 0x10);
static_assert(sizeof(FBitArray) == 0x20);
static_assert(sizeof(TSparseArray<int32_t>) == 0x38);
static_assert(sizeof(TSet<int32_t>) == (ContainerDetail::compactSets ? 0x10 : 0x50));
static_assert(sizeof(TMap<int32_t, int32_t>) == (ContainerDetail::compactSets ? 0x10 : 0x50));
static_assert(std::is_trivially_copyable_v<TMap<uint64_t, uint64_t>>);
