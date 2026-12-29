#pragma once

#include "Core/Layout/RecordBuilder.hpp"

struct FFieldClassOffsets
{
	int name = -1;
	int classFlags = -1;
	int id = -1;
	int castFlags = -1;
	int superClass = -1;
	int defaultObject = -1;
	int constructFn = -1;
	int uniqueNameIndexCounter = -1;
	RecordSize record;
};

struct FFieldOffsets
{
	int vtable = -1;
	int classPrivate = -1;
	int owner = -1;
	int ownerIsUObject = -1;
	int next = -1;
	int namePrivate = -1;
	int flagsPrivate = -1;
	int fieldVariantSize = 0;
	RecordSize record;
};
