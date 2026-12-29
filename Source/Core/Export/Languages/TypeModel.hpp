#pragma once

#include "Core/Export/DecryptionWriter.hpp"
#include "Core/Layout/MemberOffsets.hpp"
#include "Core/Reflection/Database.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Languages
{
	enum class Shape
	{
		Bytes,
		Bool,
		Scalar,
		Enum,
		Pointer,
		RawPointer,
		Struct,
		Array,
		Map,
		Set,
		String,
		Name,
		WeakPointer,
		Interface,
	};

	enum class ScalarKind
	{
		Int8,
		Int16,
		Int32,
		Int64,
		UInt8,
		UInt16,
		UInt32,
		UInt64,
		Float,
		Double,
	};

	struct ValueType
	{
		Shape shape = Shape::Bytes;
		ScalarKind scalar = ScalarKind::UInt8;
		int size = 0;
		int alignment = 1;
		const Reflection::Struct* structure = nullptr;
		const Reflection::Enum* enumeration = nullptr;
		std::vector<ValueType> arguments;
		int valueOffset = 0;
		int stride = 0;
	};

	struct MemberHook
	{
		int offset = 0;
		int size = 0;
		std::string function;
	};

	enum class LocatedKind
	{
		Address,
		Value,
		Array,
		PlayerName,
	};

	struct LocatedMember
	{
		LocatedKind kind = LocatedKind::Address;
		std::string name;
		std::string function;
		std::string typeName;
		int offset = 0;
		int size = 0;
		int stride = 0;
		int numberSize = 0;
	};

	struct Field
	{
		const Reflection::Member* source = nullptr;
		std::string name;
		std::string comment;
		ValueType type;
		int offset = 0;
		int count = 1;
		int bit = -1;

		[[nodiscard]] int Size() const { return bit >= 0 ? 1 : type.size * count; }
	};

	struct Type
	{
		const Reflection::Struct* source = nullptr;
		std::string name;
		std::string path;
		const Reflection::Struct* base = nullptr;
		bool isObject = false;
		int size = 0;
		int stride = 0;
		int baseSize = 0;
		std::vector<Field> fields;
		std::vector<MemberHook> hooks;
		std::vector<LocatedMember> locatedMembers;
	};

	struct EnumEntry
	{
		std::string name;
		int64_t value = 0;
	};

	struct EnumType
	{
		const Reflection::Enum* source = nullptr;
		std::string name;
		ScalarKind scalar = ScalarKind::UInt8;
		std::vector<EnumEntry> entries;
	};

	struct Package
	{
		std::string name;
		std::string fileName;
		std::vector<Type> types;
		std::vector<EnumType> enums;
	};

	struct NameRules
	{
		std::span<const std::string_view> keywords;
		std::span<const std::string_view> coreTypes;
		std::span<const std::string_view> memberNames;
		bool rejectsOwnTypeName = false;
	};

	class NameSet
	{
	public:
		explicit NameSet(const std::span<const std::string_view> reserved = {})
		{
			for (const auto name : reserved)
				used.emplace(name);
		}

		[[nodiscard]] std::string Add(std::string name);

	private:
		std::unordered_set<std::string> used;
	};

	class TypeModel
	{
	public:
		TypeModel(const Reflection::Database& database, const MemberOffsets& offsets, const NameRules& rules);

		void AddDecryption(const DecryptionWriter::Plan& plan);

		[[nodiscard]] std::vector<MemberHook> HooksOf(const Type& type) const;

		[[nodiscard]] bool HasHooks(const ValueType& type) const;

		[[nodiscard]] bool IsEncrypted(const Type& type, const Field& field) const;

		[[nodiscard]] bool HasNameHooks() const { return hasNameHooks; }

		[[nodiscard]] const std::vector<Package>& Packages() const { return packages; }

		[[nodiscard]] const std::string& NameOf(const Reflection::Struct& structure) const { return structNames.at(&structure); }

		[[nodiscard]] const std::string& NameOf(const Reflection::Enum& enumeration) const { return enumNames.at(&enumeration); }

		[[nodiscard]] bool IsObject(const Reflection::Struct& structure) const { return objects.contains(&structure); }

		[[nodiscard]] const Field* FindField(std::string_view typeName, std::string_view fieldName) const;

		[[nodiscard]] const Type* Find(const Reflection::Struct& structure) const;

		[[nodiscard]] int PointerSize() const { return pointerSize; }

		[[nodiscard]] int NameSize() const { return nameSize; }

		[[nodiscard]] int ContainerSize() const { return containerSize; }

	private:
		void NameTypes(const Reflection::Database& database);

		[[nodiscard]] std::vector<Field> FieldsOf(const Reflection::Struct& structure, int typeSize, const std::string& typeName) const;

		[[nodiscard]] ValueType Resolve(const Reflection::FieldType& type, int size) const;

		[[nodiscard]] ValueType ResolveElement(const Reflection::FieldType& type) const;

		[[nodiscard]] ValueType ResolveContainer(const Reflection::FieldType& type, int size) const;

		void RestoreHiddenTypes(Type& type, const std::unordered_map<std::string, std::string>& functions) const;

		[[nodiscard]] std::vector<MemberHook> OwnHooks(const Type& type, const std::unordered_map<std::string, std::string>& functions) const;

		[[nodiscard]] std::vector<LocatedMember> LocatedMembers(const Type& type, const std::unordered_map<std::string, std::string>& functions) const;

		NameRules rules;
		bool hasNameHooks = false;
		int pointerSize = 8;
		int nameSize = 8;
		int containerSize = Reflection::sparseContainerSize;
		std::vector<Package> packages;
		std::unordered_map<const Reflection::Struct*, std::string> structNames;
		std::unordered_map<const Reflection::Enum*, std::string> enumNames;
		std::unordered_set<const Reflection::Struct*> objects;
		std::unordered_map<std::string, std::pair<size_t, size_t>> typesByName;
		std::unordered_map<const Reflection::Struct*, std::pair<size_t, size_t>> typesBySource;
	};

	[[nodiscard]] std::string SafeName(std::string_view name, std::span<const std::string_view> keywords);

	[[nodiscard]] std::string IndentWithSpaces(std::string_view source, int removedTabs = 0);

	[[nodiscard]] ScalarKind ScalarOfEnum(const Reflection::Enum& enumeration);

	[[nodiscard]] int SizeOf(ScalarKind kind);

	[[nodiscard]] bool IsUnsigned(ScalarKind kind);

	[[nodiscard]] std::string EnumLiteral(ScalarKind kind, int64_t value);

	[[nodiscard]] std::string Signature(const Reflection::Function& function);
}
