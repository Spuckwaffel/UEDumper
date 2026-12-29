#pragma once

#include "Core/Live/Containers.hpp"
#include "Core/Live/Layout.hpp"

#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

class Engine;

namespace Live
{
	class ValueReader;
	class StructValue;
	class EnumValue;

	using SnapshotStorage = std::shared_ptr<const std::vector<std::byte>>;

	inline constexpr int maxStringLength = 1024;

	struct WeakObjectReference
	{
		int32_t objectIndex = 0;
		int32_t serialNumber = 0;
	};

	struct TextLayout
	{
		int dataOffset = 0;
		int textOffset = 0x28;
		int lengthOffset = 0x30;
	};

	class FieldValue
	{
	public:
		FieldValue() = default;

		[[nodiscard]] bool IsValid() const;

		[[nodiscard]] explicit operator bool() const { return IsValid(); }

		[[nodiscard]] const Reflection::Member* GetInfo() const { return IsValid() ? &info : nullptr; }

		[[nodiscard]] const std::string& GetName() const { return info.name; }

		[[nodiscard]] std::string GetTypeName() const { return info.type.ToCpp(false); }

		[[nodiscard]] int GetOffset() const { return info.offset; }

		[[nodiscard]] int GetSize() const;

		[[nodiscard]] uint64_t GetAddress() const { return IsValid() ? address : 0; }

		[[nodiscard]] bool IsPadding() const { return info.missed; }

		[[nodiscard]] bool IsStruct() const;

		[[nodiscard]] bool IsEnum() const;

		[[nodiscard]] std::span<const std::byte> GetBytes() const;

		template <typename T>
		[[nodiscard]] T As() const
		{
			static_assert(std::is_trivially_copyable_v<T>, "Field values can only be copied into trivially-copyable types");

			if (!IsValid() || sizeof(T) > static_cast<size_t>(GetSize()))
				return T{};

			if constexpr (std::is_same_v<std::remove_cv_t<T>, bool>)
			{
				if (info.isBit)
				{
					const auto byte = std::to_integer<uint8_t>((*storage)[storageOffset]);
					return (byte & (1 << info.bitOffset)) != 0;
				}
			}

			T value{};
			std::memcpy(&value, storage->data() + storageOffset, sizeof(T));

			return value;
		}

		[[nodiscard]] StructValue AsStruct() const;

		[[nodiscard]] EnumValue AsEnum() const;

		[[nodiscard]] std::string AsString() const;

		[[nodiscard]] WeakObjectReference AsWeakObject() const;

	private:
		friend class StructValue;

		FieldValue(const ValueReader* reader, SnapshotStorage storage, Reflection::Member info, size_t storageOffset, uint64_t address, StructLayoutMode layoutMode);

		const ValueReader* reader = nullptr;
		SnapshotStorage storage;
		Reflection::Member info;
		size_t storageOffset = 0;
		uint64_t address = 0;
		StructLayoutMode layoutMode = StructLayoutMode::IncludePadding;
	};

	class StructValue
	{
	public:
		StructValue() = default;

		[[nodiscard]] bool IsValid() const;

		[[nodiscard]] explicit operator bool() const { return IsValid(); }

		[[nodiscard]] int GetSize() const;

		[[nodiscard]] size_t GetFieldCount() const;

		[[nodiscard]] std::vector<Reflection::Member> GetFields() const;

		[[nodiscard]] FieldValue GetAt(size_t index) const;

	private:
		friend class FieldValue;
		friend class ValueReader;

		StructValue(const ValueReader* reader, SnapshotStorage storage, const Reflection::Struct* info, size_t storageOffset, uint64_t address, StructLayoutMode layoutMode);

		[[nodiscard]] FieldValue MakeField(Reflection::Member member) const;

		const ValueReader* reader = nullptr;
		SnapshotStorage storage;
		const Reflection::Struct* info = nullptr;
		size_t storageOffset = 0;
		uint64_t address = 0;
		StructLayoutMode layoutMode = StructLayoutMode::IncludePadding;
	};

	class EnumValue
	{
	public:
		EnumValue() = default;

		EnumValue(const ValueReader& reader, std::string enumName, uint64_t rawValue, int size);

		[[nodiscard]] bool IsValid() const { return size != 0; }

		[[nodiscard]] explicit operator bool() const { return IsValid(); }

		[[nodiscard]] const Reflection::Enum* GetInfo() const;

		[[nodiscard]] int64_t GetValue() const { return value; }

		[[nodiscard]] std::string GetName() const;

		[[nodiscard]] std::string ToString() const;

	private:
		const ValueReader* reader = nullptr;
		std::string enumName;
		int64_t value = 0;
		int size = 0;
	};

	[[nodiscard]] std::string EnumNameOf(const Reflection::FieldType& type);

	class ValueReader
	{
	public:
		ValueReader(Engine& engine, const Reflection::Database& database);

		[[nodiscard]] const Layout& GetLayout() const { return layout; }

		[[nodiscard]] const Process& GetProcess() const;

		[[nodiscard]] StructValue ReadStruct(uint64_t structAddress, const Reflection::Struct* structure, StructLayoutMode layoutMode = StructLayoutMode::IncludePadding) const;

		[[nodiscard]] TextLayout GetTextLayout() const;

		[[nodiscard]] std::string ReadFText(uint64_t address, int maxLength = maxStringLength) const;

		[[nodiscard]] std::string DecodeFName(std::span<const std::byte> nameBytes, uint64_t address) const;

		[[nodiscard]] std::string ReadUtf16(uint64_t address, int length) const;

	private:
		Engine& engine;
		Layout layout;
	};
}
