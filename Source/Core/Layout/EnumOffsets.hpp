#pragma once

#include "Core/Layout/RecordBuilder.hpp"

struct EnumOffsets
{
	int cppType = -1;
	int names = -1;
	int cppForm = -1;
	int namesSize = 0;
	int namesCountOffset = 8;
	int valuesPointerOffset = -1;
	int entryStride = 0;
	int entryValueOffset = 0;
	int entryValueSize = 0;
	RecordSize record;
};
