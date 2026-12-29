#pragma once

#include "Core/Layout/RecordBuilder.hpp"

struct ObjectOffsets
{
	int vtable = -1;
	int objectFlags = -1;
	int internalIndex = -1;
	int classPrivate = -1;
	int namePrivate = -1;
	int outerPrivate = -1;
	RecordSize record;
};

struct UFieldOffsets
{
	int next = -1;
	RecordSize record;
};
