#pragma once

#include "Core/Layout/RecordBuilder.hpp"

struct StructOffsets
{
	int baseChainInheritance = -1;
	int superStruct = -1;
	int children = -1;
	int childProperties = -1;
	int propertiesSize = -1;
	int minAlignment = -1;
	int script = -1;
	int propertyLink = -1;
	int refLink = -1;
	int destructorLink = -1;
	int postConstructLink = -1;
	int scriptObjectReferences = -1;
	int scriptAndPropertyObjectReferences = -1;
	int unresolvedScriptProperties = -1;
	int propertyWrappers = -1;
	int fieldPathSerialNumber = -1;
	int unversionedSchema = -1;
	int unversionedGameSchema = -1;
	int unversionedEditorSchema = -1;
	int hasAssetRegistrySearchableProperties = -1;
	RecordSize record;
};
