#pragma once

#include "Core/Layout/RecordBuilder.hpp"

struct PropertyOffsets
{
	int arrayDim = -1;
	int elementSize = -1;
	int sizeFieldBytes = 4;
	int propertyFlags = -1;
	int repIndex = -1;
	int blueprintReplicationCondition = -1;
	int offset = -1;
	int repNotifyFunc = -1;
	int propertyLinkNext = -1;
	int nextRef = -1;
	int destructorLinkNext = -1;
	int postConstructLinkNext = -1;
	RecordSize record;
};

struct BytePropertyOffsets
{
	int enumObject = -1;
	RecordSize record;
};

struct BoolPropertyOffsets
{
	int fieldSize = -1;
	int byteOffset = -1;
	int byteMask = -1;
	int fieldMask = -1;
	RecordSize record;
};

struct ObjectPropertyOffsets
{
	int propertyClass = -1;
	RecordSize record;
};

struct ClassPropertyOffsets
{
	int metaClass = -1;
	RecordSize record;
};

struct InterfacePropertyOffsets
{
	int interfaceClass = -1;
	RecordSize record;
};

struct StructPropertyOffsets
{
	int structObject = -1;
	RecordSize record;
};

struct ArrayPropertyOffsets
{
	int inner = -1;
	int arrayFlags = -1;
	RecordSize record;
};

struct MapPropertyOffsets
{
	int keyProperty = -1;
	int valueProperty = -1;
	RecordSize record;
};

struct SetPropertyOffsets
{
	int elementProperty = -1;
	RecordSize record;
};

struct DelegatePropertyOffsets
{
	int signatureFunction = -1;
	RecordSize record;
};

struct EnumPropertyOffsets
{
	int underlyingProperty = -1;
	int enumObject = -1;
	RecordSize record;
};

struct FieldPathPropertyOffsets
{
	int propertyClass = -1;
	RecordSize record;
};

struct PropertyFamilyOffsets
{
	PropertyOffsets property;
	BytePropertyOffsets byteProperty;
	BoolPropertyOffsets boolProperty;
	ObjectPropertyOffsets objectProperty;
	ClassPropertyOffsets classProperty;
	ClassPropertyOffsets softClassProperty;
	InterfacePropertyOffsets interfaceProperty;
	StructPropertyOffsets structProperty;
	ArrayPropertyOffsets arrayProperty;
	MapPropertyOffsets mapProperty;
	SetPropertyOffsets setProperty;
	DelegatePropertyOffsets delegateProperty;
	DelegatePropertyOffsets multicastDelegateProperty;
	EnumPropertyOffsets enumProperty;
	FieldPathPropertyOffsets fieldPathProperty;
};
