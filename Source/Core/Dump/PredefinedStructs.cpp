#include "Core/Dump/PredefinedStructs.hpp"

#include "Core/Reflection/BasicTypes.hpp"

#include <algorithm>

using Reflection::Enum;
using Reflection::FieldType;
using Reflection::Member;
using Reflection::Struct;

namespace
{
	constexpr int pointerSize = 8;
	constexpr int arraySize = 16;
	constexpr int objectFlagsSize = 4;
	constexpr int weakObjectPtrSize = 8;
	constexpr int persistentObjectPtrSize = 16;
	constexpr int uniqueObjectGuidSize = 16;
	constexpr int lazyObjectPtrSize = 28;
	constexpr int textDataSize = 0x38;
	constexpr int textSize = 0x18;
	constexpr int scriptInterfaceSize = 16;
	constexpr int fieldPathSize = 0x20;
	constexpr int sparseDelegateSize = 1;
	constexpr int structBaseChainSize = 16;

	std::string Text(const std::string_view text)
	{
		return std::string(text);
	}

	void SortByOffset(Struct& structure)
	{
		std::ranges::sort(structure.definedMembers, {}, &Member::offset);
	}

	void KeepMembersInside(Struct& structure, const int startOffset)
	{
		std::erase_if(structure.definedMembers, [&structure, startOffset](const Member& member) { return member.offset < startOffset || member.offset + member.size > structure.size; });
	}

	void DropOverlaps(Struct& structure)
	{
		std::vector<Member> kept;

		for (auto& member : structure.definedMembers)
		{
			const bool overlaps = std::ranges::any_of(kept, [&member](const Member& other) { return member.offset < other.offset + other.size && other.offset < member.offset + member.size; });

			if (!overlaps)
				kept.push_back(std::move(member));
		}

		structure.definedMembers = std::move(kept);
	}

	Struct MakeStruct(std::string fullName, std::string cppName, const int size, const bool isClass)
	{
		Struct structure;
		structure.fullName = std::move(fullName);
		structure.cppName = std::move(cppName);
		structure.size = size;
		structure.maxSize = size;
		structure.isClass = isClass;

		return structure;
	}

	int SizeOrRecord(const int gameSize, const int recordSize)
	{
		return gameSize > 0 ? gameSize : recordSize;
	}

	void OverrideStructs(Reflection::Database& database, const MemberOffsets& offsets, const bool usesLowercaseStruct, const GameStructSizes& gameSizes)
	{
		using namespace Reflection::BasicTypes;

		auto object = MakeStruct("/Script/CoreUObject.Object", "UObject", SizeOrRecord(gameSizes.object, offsets.object.record.size), true);
		object.definedMembers = {
			{ { false, PropertyKind::ObjectProperty, "uint64_t" }, "vtable", offsets.object.vtable, pointerSize },
			{ { true, PropertyKind::EnumProperty, "EObjectFlags" }, "ObjectFlags", offsets.object.objectFlags, objectFlagsSize },
			{ { false, PropertyKind::IntProperty, "int" }, "InternalIndex", offsets.object.internalIndex, 4 },
			{ { true, PropertyKind::ObjectProperty, "UClass" }, "ClassPrivate", offsets.object.classPrivate, pointerSize },
			{ { true, PropertyKind::NameProperty, "FName" }, "NamePrivate", offsets.object.namePrivate, offsets.name.record.size },
			{ { true, PropertyKind::ObjectProperty, "UObject" }, "OuterPrivate", offsets.object.outerPrivate, pointerSize },
		};

		KeepMembersInside(object, 0);
		DropOverlaps(object);
		SortByOffset(object);

		database.OverrideStruct(object);

		auto field = MakeStruct("/Script/CoreUObject.Field", "UField", SizeOrRecord(gameSizes.field, offsets.field.record.size), true);
		field.inherited = true;
		field.superNames = { "UObject" };
		field.definedMembers = {
			{ { true, PropertyKind::ObjectProperty, "UField" }, "Next", offsets.field.next, pointerSize },
		};

		KeepMembersInside(field, object.size);

		database.OverrideStruct(field);

		auto structure = MakeStruct(usesLowercaseStruct ? "/Script/CoreUObject.struct" : "/Script/CoreUObject.Struct", "UStruct", SizeOrRecord(gameSizes.structure, offsets.structure.record.size), true);
		structure.inherited = true;
		structure.superNames = { "UField", "UObject" };
		structure.definedMembers = {
			{ { true, PropertyKind::ObjectProperty, "UStruct" }, "SuperStruct", offsets.structure.superStruct, pointerSize },
			{ { true, PropertyKind::ObjectProperty, "UField" }, "Children", offsets.structure.children, pointerSize },
		};

		if (offsets.structure.baseChainInheritance >= 0)
		{
			structure.definedMembers.push_back({ { false, PropertyKind::ObjectProperty, "FStructBaseChain**" }, "StructBaseChainArray", offsets.structure.baseChainInheritance, pointerSize });
			structure.definedMembers.push_back({ { false, PropertyKind::IntProperty, Text(Int32) }, "NumStructBasesInChainMinusOne", offsets.structure.baseChainInheritance + pointerSize, static_cast<int>(sizeof(int32_t)) });
		}

		KeepMembersInside(structure, field.size);
		DropOverlaps(structure);
		SortByOffset(structure);

		database.OverrideStruct(structure);
	}

	void AddStructs(Reflection::Database& database, const MemberOffsets& offsets)
	{
		using namespace Reflection::BasicTypes;

		auto name = MakeStruct("/Custom/FName", "FName", offsets.name.record.size, false);
		name.definedMembers = {
			{ { false, PropertyKind::IntProperty, "int" }, "ComparisonIndex", offsets.name.comparisonIndex, 4 },
		};

		if (offsets.name.HasSeparateNumber())
			name.definedMembers.push_back({ { false, PropertyKind::IntProperty, "int" }, "Number", offsets.name.number, 4 });

		if (offsets.name.displayIndex >= 0)
			name.definedMembers.push_back({ { false, PropertyKind::IntProperty, "int" }, "DisplayIndex", offsets.name.displayIndex, 4 });

		SortByOffset(name);
		database.CreateStruct(name);

		auto array = MakeStruct("/Custom/TArray", "TArray", arraySize, false);
		array.definedMembers = {
			{ { false, PropertyKind::ObjectProperty, "T" }, "Data", 0, pointerSize },
			{ { false, PropertyKind::IntProperty, Text(Int32) }, "Count", 8, 4 },
			{ { false, PropertyKind::IntProperty, Text(Int32) }, "Max", 12, 4 },
		};
		database.CreateStruct(array);

		auto string = MakeStruct("/Custom/FString", "FString", arraySize, false);
		string.inherited = true;
		string.superNames = { "TArray" };
		database.CreateStruct(string);

		auto enumAsByte = MakeStruct("/Custom/TEnumAsByte", "TEnumAsByte", 1, true);
		enumAsByte.definedMembers = {
			{ { false, PropertyKind::Int8Property, Text(UInt8) }, "value", 0, 1 },
		};
		database.CreateStruct(enumAsByte);

		auto weakObjectPtr = MakeStruct("/Custom/FWeakObjectPtr", "FWeakObjectPtr", weakObjectPtrSize, true);
		weakObjectPtr.definedMembers = {
			{ { false, PropertyKind::IntProperty, Text(Int32) }, "ObjectIndex", 0, 4 },
			{ { false, PropertyKind::IntProperty, Text(Int32) }, "ObjectSerialNumber", 4, 4 },
		};
		database.CreateStruct(weakObjectPtr);

		auto templateWeakObjectPtr = MakeStruct("/Custom/TWeakObjectPtr", "TWeakObjectPtr", weakObjectPtrSize, true);
		templateWeakObjectPtr.superNames = { "FWeakObjectPtr" };
		database.CreateStruct(templateWeakObjectPtr);

		const std::vector<Member> persistentMembers{
			{ { true, PropertyKind::ObjectProperty, "FWeakObjectPtr" }, "WeakPtr", 0, pointerSize },
			{ { false, PropertyKind::IntProperty, Text(Int32) }, "TagAtLastTest", 8, 4 },
			{ { false, PropertyKind::ObjectProperty, "TObjectID" }, "ObjectID", 12, 4 },
		};

		auto persistentObjectPtr = MakeStruct("/Custom/TPersistentObjectPtr", "TPersistentObjectPtr", persistentObjectPtrSize, true);
		persistentObjectPtr.noFixedSize = true;
		persistentObjectPtr.definedMembers = persistentMembers;
		database.CreateStruct(persistentObjectPtr);

		auto uniqueObjectGuid = MakeStruct("/Custom/FUniqueObjectGuid", "FUniqueObjectGuid", uniqueObjectGuidSize, true);
		uniqueObjectGuid.definedMembers = {
			{ { false, PropertyKind::UInt32Property, Text(UInt32) }, "A", 0, 4 },
			{ { false, PropertyKind::UInt32Property, Text(UInt32) }, "B", 4, 4 },
			{ { false, PropertyKind::UInt32Property, Text(UInt32) }, "C", 8, 4 },
			{ { false, PropertyKind::UInt32Property, Text(UInt32) }, "D", 12, 4 },
		};
		database.CreateStruct(uniqueObjectGuid);

		auto lazyObjectPtr = MakeStruct("/Custom/TLazyObjectPtr", "TLazyObjectPtr", lazyObjectPtrSize, true);
		lazyObjectPtr.noFixedSize = true;
		lazyObjectPtr.superNames = { "TPersistentObjectPtr" };
		lazyObjectPtr.definedMembers = persistentMembers;
		database.CreateStruct(lazyObjectPtr);

		const int softObjectPathSize = (offsets.name.record.size + pointerSize - 1) / pointerSize * pointerSize + arraySize;
		const int softObjectPtrSize = persistentObjectPtrSize + softObjectPathSize;

		auto softObjectPtr = MakeStruct("/Custom/FSoftObjectPtr", "FSoftObjectPtr", softObjectPtrSize, true);
		softObjectPtr.noFixedSize = true;
		database.CreateStruct(softObjectPtr);

		auto templateSoftObjectPtr = MakeStruct("/Custom/TSoftObjectPtr", "TSoftObjectPtr", softObjectPtrSize, true);
		templateSoftObjectPtr.noFixedSize = true;
		templateSoftObjectPtr.superNames = { "FSoftObjectPtr" };
		database.CreateStruct(templateSoftObjectPtr);

		auto softClassPtr = MakeStruct("/Custom/TSoftClassPtr", "TSoftClassPtr", softObjectPtrSize, true);
		softClassPtr.noFixedSize = true;
		softClassPtr.superNames = { "FSoftObjectPtr" };
		database.CreateStruct(softClassPtr);

		auto textData = MakeStruct("/Custom/FTextData", "FTextData", textDataSize, false);
		textData.definedMembers = {
			{ { false, PropertyKind::Unknown, "wchar_t*" }, "Name", 0x28, pointerSize },
			{ { false, PropertyKind::IntProperty, Text(Int32) }, "Length", 0x30, 4 },
		};
		database.CreateStruct(textData);

		auto text = MakeStruct("/Custom/FText", "FText", textSize, false);
		text.definedMembers = {
			{ { true, PropertyKind::ObjectProperty, "FTextData" }, "Data", 0, pointerSize },
		};
		database.CreateStruct(text);

		auto map = MakeStruct("/Custom/TMap", "TMap", Reflection::sparseContainerSize, false);
		map.noFixedSize = true;
		map.definedMembers = {
			{ { true, PropertyKind::ObjectProperty, "TArray" }, "Data", 0, arraySize },
			{ { false, PropertyKind::ArrayProperty, Text(UnsignedChar) }, "UnknownData01[0x40]", arraySize, 0x40 },
		};
		database.CreateStruct(map);

		auto set = MakeStruct("/Custom/TSet", "TSet", Reflection::sparseContainerSize, false);
		set.noFixedSize = true;
		set.definedMembers = {
			{ { true, PropertyKind::ObjectProperty, "TArray" }, "Data", 0, arraySize },
			{ { false, PropertyKind::ArrayProperty, Text(UnsignedChar) }, "UnknownData01[0x40]", arraySize, 0x40 },
		};
		database.CreateStruct(set);

		auto scriptInterface = MakeStruct("/Custom/TScriptInterface", "TScriptInterface", scriptInterfaceSize, true);
		scriptInterface.definedMembers = {
			{ { false, PropertyKind::ObjectProperty, "uint64_t*" }, "ObjectPointer", 0, pointerSize },
			{ { false, PropertyKind::ObjectProperty, "void*" }, "InterfacePointer", pointerSize, pointerSize },
		};
		database.CreateStruct(scriptInterface);

		auto fieldPath = MakeStruct("/Custom/FFieldPath", "FFieldPath", fieldPathSize, false);
		fieldPath.definedMembers = {
			{ { false, PropertyKind::ObjectProperty, "void*" }, "ResolvedField", 0, pointerSize },
			{ { true, PropertyKind::StructProperty, "FWeakObjectPtr" }, "ResolvedOwner", pointerSize, weakObjectPtrSize },
			{ { true, PropertyKind::ObjectProperty, "TArray" }, "Path", pointerSize + weakObjectPtrSize, arraySize },
		};
		database.CreateStruct(fieldPath);

		auto delegate = MakeStruct("/Custom/FDelegateProperty", "FDelegateProperty", weakObjectPtrSize + offsets.name.record.size, false);
		delegate.definedMembers = {
			{ { true, PropertyKind::StructProperty, "FWeakObjectPtr" }, "Object", 0, weakObjectPtrSize },
			{ { true, PropertyKind::NameProperty, "FName" }, "FunctionName", weakObjectPtrSize, offsets.name.record.size },
		};
		database.CreateStruct(delegate);

		auto inlineDelegate = MakeStruct("/Custom/FMulticastInlineDelegate", "FMulticastInlineDelegate", arraySize, false);
		inlineDelegate.definedMembers = {
			{ { true, PropertyKind::ObjectProperty, "TArray" }, "InvocationList", 0, arraySize },
		};
		database.CreateStruct(inlineDelegate);

		auto sparseDelegate = MakeStruct("/Custom/FMulticastSparseDelegate", "FMulticastSparseDelegate", sparseDelegateSize, false);
		sparseDelegate.definedMembers = {
			{ { false, PropertyKind::Int8Property, Text(UInt8) }, "UnknownData", 0, sparseDelegateSize },
		};
		database.CreateStruct(sparseDelegate);

		auto structBaseChain = MakeStruct("/Custom/FStructBaseChain", "FStructBaseChain", structBaseChainSize, false);
		structBaseChain.noFixedSize = true;
		structBaseChain.definedMembers = {
			{ { false, PropertyKind::ObjectProperty, "FStructBaseChain**" }, "StructBaseChainArray", 0, pointerSize },
			{ { false, PropertyKind::IntProperty, Text(Int32) }, "NumStructBasesInChainMinusOne", pointerSize, static_cast<int>(sizeof(int32_t)) },
		};
		database.CreateStruct(structBaseChain);
	}

	void AddEnums(Reflection::Database& database)
	{
		Enum objectFlags;
		objectFlags.fullName = "/Custom/EObjectFlags";
		objectFlags.cppName = "EObjectFlags";
		objectFlags.size = objectFlagsSize;
		objectFlags.type = Text(Reflection::BasicTypes::UInt32);
		objectFlags.members = {
			{ "RF_NoFlags", 0x00000000 },
			{ "RF_Public", 0x00000001 },
			{ "RF_Standalone", 0x00000002 },
			{ "RF_MarkAsNative", 0x00000004 },
			{ "RF_Transactional", 0x00000008 },
			{ "RF_ClassDefaultObject", 0x00000010 },
			{ "RF_ArchetypeObject", 0x00000020 },
			{ "RF_Transient", 0x00000040 },
			{ "RF_MarkAsRootSet", 0x00000080 },
			{ "RF_TagGarbageTemp", 0x00000100 },
			{ "RF_NeedInitialization", 0x00000200 },
			{ "RF_NeedLoad", 0x00000400 },
			{ "RF_KeepForCooker", 0x00000800 },
			{ "RF_NeedPostLoad", 0x00001000 },
			{ "RF_NeedPostLoadSubobjects", 0x00002000 },
			{ "RF_NewerVersionExists", 0x00004000 },
			{ "RF_BeginDestroyed", 0x00008000 },
			{ "RF_FinishDestroyed", 0x00010000 },
			{ "RF_BeingRegenerated", 0x00020000 },
			{ "RF_DefaultSubObject", 0x00040000 },
			{ "RF_WasLoaded", 0x00080000 },
			{ "RF_TextExportTransient", 0x00100000 },
			{ "RF_LoadCompleted", 0x00200000 },
			{ "RF_InheritableComponentTemplate", 0x00400000 },
			{ "RF_DuplicateTransient", 0x00800000 },
			{ "RF_StrongRefOnFrame", 0x01000000 },
			{ "RF_NonPIEDuplicateTransient", 0x02000000 },
			{ "RF_Dynamic", 0x04000000 },
			{ "RF_WillBeLoaded", 0x08000000 },
		};

		database.CreateEnum(objectFlags);
	}

	void OverrideUnknownMembers(Reflection::Database& database, const int objectSize)
	{
		Struct engine;
		engine.fullName = "/Script/Engine.Engine";
		engine.cppName = "UEngine";
		engine.definedMembers = {
			{ { true, PropertyKind::MulticastDelegateProperty, "FSimpleMulticastDelegate" }, "OnPostEngineInit", objectSize, pointerSize },
		};

		database.OverrideStructMembers(engine);
	}
}

void RegisterPredefinedStructs(Reflection::Database& database, const MemberOffsets& offsets, const bool usesLowercaseStruct, const GameStructSizes& gameSizes)
{
	OverrideStructs(database, offsets, usesLowercaseStruct, gameSizes);
	AddStructs(database, offsets);
	AddEnums(database);
	OverrideUnknownMembers(database, SizeOrRecord(gameSizes.object, offsets.object.record.size));
}
