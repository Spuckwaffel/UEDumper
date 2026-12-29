#include "Core/Layout/MemberOffsets.hpp"

namespace
{
	constexpr int pointerSize = RecordBuilder::pointerSize;
	constexpr int arraySize = RecordBuilder::arraySize;

	PropertyOffsets ComputePropertyOffsets(const RecordSize& base, const CompilerAbi abi, const int nameSize, const EngineVersion version, const bool fieldBased, const EngineFeatures& features)
	{
		PropertyOffsets offsets;
		offsets.sizeFieldBytes = features.shortPropertySizes ? 2 : 4;

		RecordBuilder property(base, abi);

		offsets.arrayDim = property.Add(4, 4);
		offsets.elementSize = property.Add(4, 4);
		offsets.propertyFlags = property.Add(8, 8);
		offsets.repIndex = property.Add(2, 2);

		const bool repNotifyAfterLinks = fieldBased && version >= EngineVersion::UE5_03;

		if (fieldBased || version >= EngineVersion::UE4_18)
		{
			offsets.blueprintReplicationCondition = property.Add(1, 1);

			if (fieldBased && version >= EngineVersion::UE5_05 && features.editorOnlyData)
				property.Add(4, 4);

			offsets.offset = property.Add(4, 4);

			if (!repNotifyAfterLinks)
				offsets.repNotifyFunc = property.Add(nameSize, 4);
		}
		else
		{
			const int nameAlignment = version >= EngineVersion::UE4_11 ? 8 : 4;

			offsets.repNotifyFunc = property.Add(nameSize, nameAlignment);
			offsets.offset = property.Add(4, 4);

			if (version >= EngineVersion::UE4_14)
				offsets.blueprintReplicationCondition = property.Add(1, 1);
		}

		offsets.propertyLinkNext = property.AddPointer();
		offsets.nextRef = property.AddPointer();
		offsets.destructorLinkNext = property.AddPointer();
		offsets.postConstructLinkNext = property.AddPointer();

		if (repNotifyAfterLinks)
			offsets.repNotifyFunc = property.Add(nameSize, 4);

		offsets.record = property.Finish();

		return offsets;
	}

	RecordSize SinglePointer(const RecordSize& base, const CompilerAbi abi, int& pointerOffset)
	{
		RecordBuilder builder(base, abi);
		pointerOffset = builder.AddPointer();

		return builder.Finish();
	}

	RecordSize PointerPair(const RecordSize& base, const CompilerAbi abi, int& firstOffset, int& secondOffset)
	{
		RecordBuilder builder(base, abi);
		firstOffset = builder.AddPointer();
		secondOffset = builder.AddPointer();

		return builder.Finish();
	}

	PropertyFamilyOffsets ComputePropertyFamily(const RecordSize& base, const CompilerAbi abi, const int nameSize, const EngineVersion version, const bool fieldBased, const EngineFeatures& features)
	{
		PropertyFamilyOffsets family;
		family.property = ComputePropertyOffsets(base, abi, nameSize, version, fieldBased, features);

		const auto& property = family.property.record;

		family.byteProperty.record = SinglePointer(property, abi, family.byteProperty.enumObject);

		RecordBuilder boolProperty(property, abi);
		family.boolProperty.fieldSize = boolProperty.Add(1, 1);
		family.boolProperty.byteOffset = boolProperty.Add(1, 1);
		family.boolProperty.byteMask = boolProperty.Add(1, 1);
		family.boolProperty.fieldMask = boolProperty.Add(1, 1);
		family.boolProperty.record = boolProperty.Finish();

		family.objectProperty.record = SinglePointer(property, abi, family.objectProperty.propertyClass);

		const auto& objectProperty = family.objectProperty.record;

		family.classProperty.record = SinglePointer(objectProperty, abi, family.classProperty.metaClass);
		family.softClassProperty.record = SinglePointer(objectProperty, abi, family.softClassProperty.metaClass);
		family.interfaceProperty.record = SinglePointer(property, abi, family.interfaceProperty.interfaceClass);
		family.structProperty.record = SinglePointer(property, abi, family.structProperty.structObject);

		RecordBuilder arrayProperty(property, abi);

		if (!fieldBased)
		{
			family.arrayProperty.inner = arrayProperty.AddPointer();
		}
		else if (version < EngineVersion::UE5_03)
		{
			family.arrayProperty.inner = arrayProperty.AddPointer();
			family.arrayProperty.arrayFlags = arrayProperty.Add(4, 4);
		}
		else
		{
			family.arrayProperty.arrayFlags = arrayProperty.Add(4, 4);
			family.arrayProperty.inner = arrayProperty.AddPointer();
		}

		family.arrayProperty.record = arrayProperty.Finish();

		family.mapProperty.record = PointerPair(property, abi, family.mapProperty.keyProperty, family.mapProperty.valueProperty);

		family.setProperty.record = SinglePointer(property, abi, family.setProperty.elementProperty);

		family.delegateProperty.record = SinglePointer(property, abi, family.delegateProperty.signatureFunction);

		family.multicastDelegateProperty.record = SinglePointer(property, abi, family.multicastDelegateProperty.signatureFunction);

		family.enumProperty.record = PointerPair(property, abi, family.enumProperty.underlyingProperty, family.enumProperty.enumObject);

		if (fieldBased)
			family.fieldPathProperty.record = SinglePointer(property, abi, family.fieldPathProperty.propertyClass);

		return family;
	}

	void VisitPropertyFamily(const std::string_view prefix, PropertyFamilyOffsets& family, const std::function<void(std::string_view, std::string_view, int&)>& visit)
	{
		const auto className = [prefix](const char* name) { return std::string(prefix) + name; };

		const auto property = className("Property");
		visit(property, "ArrayDim", family.property.arrayDim);
		visit(property, "ElementSize", family.property.elementSize);
		visit(property, "PropertyFlags", family.property.propertyFlags);
		visit(property, "Offset_Internal", family.property.offset);

		visit(className("ByteProperty"), "Enum", family.byteProperty.enumObject);

		const auto boolProperty = className("BoolProperty");
		visit(boolProperty, "FieldSize", family.boolProperty.fieldSize);
		visit(boolProperty, "ByteOffset", family.boolProperty.byteOffset);
		visit(boolProperty, "ByteMask", family.boolProperty.byteMask);
		visit(boolProperty, "FieldMask", family.boolProperty.fieldMask);

		visit(className("ObjectPropertyBase"), "PropertyClass", family.objectProperty.propertyClass);
		visit(className("ClassProperty"), "MetaClass", family.classProperty.metaClass);
		visit(className("SoftClassProperty"), "MetaClass", family.softClassProperty.metaClass);
		visit(className("InterfaceProperty"), "InterfaceClass", family.interfaceProperty.interfaceClass);
		visit(className("StructProperty"), "Struct", family.structProperty.structObject);

		const auto arrayProperty = className("ArrayProperty");
		visit(arrayProperty, "Inner", family.arrayProperty.inner);

		const auto mapProperty = className("MapProperty");
		visit(mapProperty, "KeyProp", family.mapProperty.keyProperty);
		visit(mapProperty, "ValueProp", family.mapProperty.valueProperty);

		visit(className("SetProperty"), "ElementProp", family.setProperty.elementProperty);
		visit(className("DelegateProperty"), "SignatureFunction", family.delegateProperty.signatureFunction);

		visit(className("MulticastDelegateProperty"), "SignatureFunction", family.multicastDelegateProperty.signatureFunction);

		const auto enumProperty = className("EnumProperty");
		visit(enumProperty, "UnderlyingProp", family.enumProperty.underlyingProperty);
		visit(enumProperty, "Enum", family.enumProperty.enumObject);

		visit(className("FieldPathProperty"), "PropertyClass", family.fieldPathProperty.propertyClass);
	}
}

namespace
{
	ClassOffsets ComputeClassOffsets(const RecordSize& structRecord, const CompilerAbi abi, const int nameSize, const EngineVersion version, const EngineFeatures& features)
	{
		ClassOffsets offsets;

		RecordBuilder builder(structRecord, abi);

		const bool hasFastIndexingTree = version >= EngineVersion::UE4_08 && version < EngineVersion::UE4_14;
		const bool hasClassBaseChain = version == EngineVersion::UE4_14 || (version > EngineVersion::UE4_14 && version < EngineVersion::UE4_22 && features.fastIsChildOf);

		if (hasFastIndexingTree)
			builder.Add(8, 4);

		if (hasClassBaseChain)
			builder.Add(16, pointerSize);

		if (version < EngineVersion::UE4_08)
		{
			builder.AddPointer();
			builder.AddPointer();
			offsets.classFlags = builder.Add(4, 4);
			offsets.classCastFlags = builder.Add(8, 8);
			builder.Add(4, 4);
		}
		else
		{
			builder.AddPointer();
			builder.AddPointer();
			builder.Add(version >= EngineVersion::UE5_01 && features.editorOnlyData ? 4 * pointerSize : pointerSize, pointerSize);

			if (version >= EngineVersion::UE5_00)
			{
				builder.Add(4, 4);
				builder.Add(4, 4);
				builder.Add(1, 1);
				builder.Add(1, 1);

				if (version >= EngineVersion::UE5_08)
				{
					builder.Add(1, 1);
					builder.Add(1, 1);
					builder.Add(4, 4);
				}
			}
			else
			{
				builder.Add(4, 4);
			}

			offsets.classFlags = builder.Add(4, 4);
			offsets.classCastFlags = builder.Add(8, 8);
		}

		offsets.classWithin = builder.AddPointer();

		if (version < EngineVersion::UE5_00 || features.editorOnlyData)
			builder.AddPointer();

		if (version >= EngineVersion::UE4_25 && features.editorOnlyData)
			builder.AddPointer();

		if (version == EngineVersion::UE4_21)
			builder.AddPointer();

		builder.Add(nameSize, 4);

		if (version >= EngineVersion::UE4_08 && version < EngineVersion::UE4_18)
			builder.Add(1, 1);

		builder.Add(arraySize, pointerSize);
		builder.Add(arraySize, pointerSize);

		if (version >= EngineVersion::UE4_25 && version < EngineVersion::UE5_00)
			builder.Add(4, 4);

		offsets.classDefaultObject = builder.AddPointer();
		offsets.record = builder.Finish();

		return offsets;
	}

	bool HasOutlineNumber(const EngineConfig& config)
	{
		if (config.features.outlineNumber)
			return true;

		const auto& overrides = config.memberOffsetOverrides;

		const auto number = overrides.find("FName.Number");
		if (number == overrides.end())
			return false;

		const auto comparisonIndex = overrides.find("FName.ComparisonIndex");

		return number->second == (comparisonIndex != overrides.end() ? comparisonIndex->second : 0);
	}
}

MemberOffsets MemberOffsets::Compute(const EngineConfig& config)
{
	MemberOffsets offsets;

	const auto version = config.version;
	const auto abi = config.abi;
	const auto& features = config.features;

	const bool hasStructBaseChain = version >= EngineVersion::UE4_22 && features.fastIsChildOf;
	const bool hasFieldProperties = features.fieldProperties;

	RecordBuilder name;
	offsets.name.comparisonIndex = name.Add(4, 4);

	if (version >= EngineVersion::UE5_01 && !HasOutlineNumber(config))
		offsets.name.number = name.Add(4, 4);

	if (features.casePreservingName)
		offsets.name.displayIndex = name.Add(4, 4);

	if (version < EngineVersion::UE5_01)
		offsets.name.number = name.Add(4, 4);

	offsets.name.record = name.Finish();

	const auto nameSize = offsets.name.record.size;

	RecordBuilder object;
	offsets.object.vtable = object.AddPointer();
	offsets.object.objectFlags = object.Add(4, 4);
	offsets.object.internalIndex = object.Add(4, 4);
	offsets.object.classPrivate = object.AddPointer();
	offsets.object.namePrivate = object.Add(nameSize, 4);
	offsets.object.outerPrivate = object.AddPointer();
	offsets.object.record = object.Finish();

	RecordBuilder field(offsets.object.record, abi);
	offsets.field.next = field.AddPointer();
	offsets.field.record = field.Finish();

	const bool hasSeparateEnumValues = version >= EngineVersion::UE5_07;

	offsets.enumeration.namesSize = hasSeparateEnumValues ? 24 : arraySize;

	RecordBuilder enumeration(offsets.field.record, abi);
	offsets.enumeration.cppType = enumeration.Add(arraySize, pointerSize);
	offsets.enumeration.names = enumeration.Add(offsets.enumeration.namesSize, pointerSize);
	offsets.enumeration.cppForm = enumeration.Add(4, 4);
	offsets.enumeration.record = enumeration.Finish();

	if (hasSeparateEnumValues)
	{
		RecordBuilder namesData;
		namesData.AddPointer();
		offsets.enumeration.valuesPointerOffset = namesData.AddPointer();
		offsets.enumeration.namesCountOffset = namesData.Add(4, 4);

		offsets.enumeration.entryStride = nameSize;
		offsets.enumeration.entryValueSize = 8;
	}
	else
	{
		offsets.enumeration.namesCountOffset = pointerSize;

		RecordBuilder enumEntry;
		enumEntry.Add(nameSize, 4);

		if (version >= EngineVersion::UE4_11)
		{
			offsets.enumeration.entryValueSize = 8;
			offsets.enumeration.entryValueOffset = enumEntry.Add(8, 8);
		}
		else if (version >= EngineVersion::UE4_09)
		{
			offsets.enumeration.entryValueSize = 1;
			offsets.enumeration.entryValueOffset = enumEntry.Add(1, 1);
		}

		offsets.enumeration.entryStride = enumEntry.Finish().size;
	}

	RecordBuilder structure(offsets.field.record, abi);

	if (hasStructBaseChain)
		offsets.structure.baseChainInheritance = structure.Add(16, pointerSize);

	offsets.structure.superStruct = structure.AddPointer();
	offsets.structure.children = structure.AddPointer();

	if (hasFieldProperties)
		offsets.structure.childProperties = structure.AddPointer();

	offsets.structure.propertiesSize = structure.Add(4, 4);

	if (version >= EngineVersion::UE4_08)
	{
		offsets.structure.minAlignment = structure.Add(4, 4);
		offsets.structure.script = structure.Add(arraySize, pointerSize);
	}
	else
	{
		offsets.structure.script = structure.Add(arraySize, pointerSize);
		offsets.structure.minAlignment = structure.Add(4, 4);
	}

	offsets.structure.propertyLink = structure.AddPointer();
	offsets.structure.refLink = structure.AddPointer();
	offsets.structure.destructorLink = structure.AddPointer();
	offsets.structure.postConstructLink = structure.AddPointer();

	if (!hasFieldProperties)
	{
		offsets.structure.scriptObjectReferences = structure.Add(arraySize, pointerSize);
	}
	else
	{
		offsets.structure.scriptAndPropertyObjectReferences = structure.Add(arraySize, pointerSize);
		offsets.structure.unresolvedScriptProperties = structure.AddPointer();

		if (features.editorOnlyData)
		{
			offsets.structure.propertyWrappers = structure.Add(arraySize, pointerSize);
			offsets.structure.fieldPathSerialNumber = structure.Add(4, 4);
		}

		if (version < EngineVersion::UE5_00)
		{
			offsets.structure.unversionedSchema = structure.AddPointer();
		}
		else
		{
			offsets.structure.unversionedGameSchema = structure.AddPointer();

			if (features.editorOnlyData)
			{
				offsets.structure.unversionedEditorSchema = structure.AddPointer();

				if (version > EngineVersion::UE5_00)
					offsets.structure.hasAssetRegistrySearchableProperties = structure.Add(1, 1);
			}
		}
	}

	offsets.structure.record = structure.Finish();

	RecordBuilder function(offsets.structure.record, abi);
	offsets.function.functionFlags = function.Add(4, 4);

	if (version < EngineVersion::UE4_18)
		offsets.function.repOffset = function.Add(2, 2);

	function.Add(1, 1);
	offsets.function.parmsSize = function.Add(2, 2);
	function.Add(2, 2);
	offsets.function.rpcId = function.Add(2, 2);
	offsets.function.rpcResponseId = function.Add(2, 2);
	offsets.function.firstPropertyToInit = function.AddPointer();

	if (version >= EngineVersion::UE4_08 && features.eventGraphFastCalls)
	{
		offsets.function.eventGraphFunction = function.AddPointer();
		offsets.function.eventGraphCallOffset = function.Add(4, 4);
	}

	if (version >= EngineVersion::UE5_00 && features.liveCoding)
		offsets.function.singletonPtr = function.AddPointer();

	offsets.function.func = function.AddPointer();
	offsets.function.record = function.Finish();

	offsets.classOffsets = ComputeClassOffsets(offsets.structure.record, abi, nameSize, version, features);

	offsets.uProperties = ComputePropertyFamily(offsets.field.record, abi, nameSize, version, false, features);

	RecordBuilder fieldClass;

	if (version >= EngineVersion::UE5_08)
		fieldClass.AddPointer();

	offsets.fieldClass.name = fieldClass.Add(nameSize, 4);

	if (version >= EngineVersion::UE5_07)
		offsets.fieldClass.classFlags = fieldClass.Add(4, 4);

	offsets.fieldClass.id = fieldClass.Add(8, 8);
	offsets.fieldClass.castFlags = fieldClass.Add(8, 8);

	if (version < EngineVersion::UE5_07)
		offsets.fieldClass.classFlags = fieldClass.Add(4, 4);

	offsets.fieldClass.superClass = fieldClass.AddPointer();
	offsets.fieldClass.defaultObject = fieldClass.AddPointer();
	offsets.fieldClass.constructFn = fieldClass.AddPointer();
	offsets.fieldClass.uniqueNameIndexCounter = fieldClass.Add(4, 4);
	offsets.fieldClass.record = fieldClass.Finish();

	offsets.ffield.fieldVariantSize = version < EngineVersion::UE5_03 ? 16 : pointerSize;

	RecordBuilder ffield;
	offsets.ffield.vtable = ffield.AddPointer();
	offsets.ffield.classPrivate = ffield.AddPointer();
	offsets.ffield.owner = ffield.Add(offsets.ffield.fieldVariantSize, pointerSize);

	if (version < EngineVersion::UE5_03)
		offsets.ffield.ownerIsUObject = offsets.ffield.owner + pointerSize;

	offsets.ffield.next = ffield.AddPointer();
	offsets.ffield.namePrivate = ffield.Add(nameSize, 4);
	offsets.ffield.flagsPrivate = ffield.Add(4, 4);
	offsets.ffield.record = ffield.Finish();

	offsets.fProperties = ComputePropertyFamily(offsets.ffield.record, abi, nameSize, version, true, features);

	if (config.autoVersion)
		offsets.ApplyOverrides(config.measuredMemberOffsets);

	return offsets;
}

void MemberOffsets::ForEach(const std::function<void(std::string_view, std::string_view, int&)>& visit)
{
	visit("FName", "ComparisonIndex", name.comparisonIndex);
	visit("FName", "Number", name.number);
	visit("FName", "DisplayIndex", name.displayIndex);

	visit("UObject", "ObjectFlags", object.objectFlags);
	visit("UObject", "InternalIndex", object.internalIndex);
	visit("UObject", "ClassPrivate", object.classPrivate);
	visit("UObject", "NamePrivate", object.namePrivate);
	visit("UObject", "OuterPrivate", object.outerPrivate);

	visit("UField", "Next", field.next);

	visit("UEnum", "Names", enumeration.names);

	visit("UStruct", "SuperStruct", structure.superStruct);
	visit("UStruct", "Children", structure.children);
	visit("UStruct", "ChildProperties", structure.childProperties);
	visit("UStruct", "PropertiesSize", structure.propertiesSize);
	visit("UStruct", "MinAlignment", structure.minAlignment);

	visit("UFunction", "FunctionFlags", function.functionFlags);
	visit("UFunction", "ParmsSize", function.parmsSize);
	visit("UFunction", "Func", function.func);

	visit("UClass", "ClassCastFlags", classOffsets.classCastFlags);
	visit("UClass", "ClassDefaultObject", classOffsets.classDefaultObject);

	visit("FFieldClass", "Name", fieldClass.name);

	visit("FField", "ClassPrivate", ffield.classPrivate);
	visit("FField", "Next", ffield.next);
	visit("FField", "NamePrivate", ffield.namePrivate);

	VisitPropertyFamily("U", uProperties, visit);
	VisitPropertyFamily("F", fProperties, visit);
}

std::vector<std::string> MemberOffsets::ApplyOverrides(const std::map<std::string, int>& overrides)
{
	std::vector<std::string> unknownNames;

	for (const auto& [memberPath, value] : overrides)
	{
		bool applied = false;

		ForEach([&](const std::string_view className, const std::string_view memberName, int& offset)
		{
			const bool matches = memberPath.size() == className.size() + 1 + memberName.size() && memberPath.starts_with(className) && memberPath[className.size()] == '.' && memberPath.ends_with(memberName);

			if (!matches)
				return;

			offset = value;
			applied = true;
		});

		if (!applied)
			unknownNames.push_back(memberPath);
	}

	return unknownNames;
}
