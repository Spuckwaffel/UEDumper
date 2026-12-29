#pragma once

#include "Core/Layout/RecordBuilder.hpp"

struct FunctionOffsets
{
	int functionFlags = -1;
	int repOffset = -1;
	int parmsSize = -1;
	int rpcId = -1;
	int rpcResponseId = -1;
	int firstPropertyToInit = -1;
	int eventGraphFunction = -1;
	int eventGraphCallOffset = -1;
	int singletonPtr = -1;
	int func = -1;
	RecordSize record;
};
