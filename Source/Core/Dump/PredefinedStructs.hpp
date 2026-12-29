#pragma once

#include "Core/Layout/MemberOffsets.hpp"
#include "Core/Reflection/Database.hpp"

struct GameStructSizes
{
	int object = 0;
	int field = 0;
	int structure = 0;
};

void RegisterPredefinedStructs(Reflection::Database& database, const MemberOffsets& offsets, bool usesLowercaseStruct, const GameStructSizes& gameSizes);
