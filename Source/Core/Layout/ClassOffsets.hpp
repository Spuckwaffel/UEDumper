#pragma once

#include "Core/Layout/RecordBuilder.hpp"

struct ClassOffsets
{
	int classFlags = -1;
	int classCastFlags = -1;
	int classWithin = -1;
	int classDefaultObject = -1;
	RecordSize record;
};
