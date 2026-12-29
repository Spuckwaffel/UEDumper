#pragma once

#include "Core/Engine/EngineVersion.hpp"

#include <cstdint>

struct ObjectArrayLayout
{
	bool chunked = true;
	bool inlineChunks = false;
	int objectsOffset = 0;
	int maxElementsOffset = 0x10;
	int numElementsOffset = 0x14;
	int maxChunksOffset = 0x18;
	int numChunksOffset = 0x1C;
	int elementsPerChunk = 0x10000;
	int itemStride = 24;
	int objectPointerOffset = 0;
	bool packedItems = false;
	uint64_t chunkPadding = 0;
	uint64_t pointerXorKey = 0;

	static ObjectArrayLayout Default(const EngineVersion version, const bool stats)
	{
		ObjectArrayLayout layout;

		if (version < EngineVersion::UE4_08)
		{
			layout.chunked = false;
			layout.maxElementsOffset = 0xC;
			layout.numElementsOffset = 0x8;
			layout.itemStride = 8;

			return layout;
		}

		if (version < EngineVersion::UE4_11)
		{
			layout.inlineChunks = true;
			layout.maxElementsOffset = 0x1000;
			layout.numElementsOffset = 0x1000;
			layout.maxChunksOffset = 0x1004;
			layout.numChunksOffset = 0x1004;
			layout.elementsPerChunk = 0x4000;
			layout.itemStride = 8;

			return layout;
		}

		if (version < EngineVersion::UE4_20)
		{
			layout.chunked = false;
			layout.maxElementsOffset = 0x8;
			layout.numElementsOffset = 0xC;
			layout.itemStride = version < EngineVersion::UE4_13 ? 16 : 24;

			return layout;
		}

		if (version >= EngineVersion::UE5_08)
		{
			layout.numElementsOffset = 0x8;
			layout.maxElementsOffset = 0xC;
			layout.numChunksOffset = 0x10;
			layout.maxChunksOffset = 0x14;
		}

		layout.elementsPerChunk = version == EngineVersion::UE4_20 ? 65 * 1024 : 64 * 1024;
		layout.itemStride = version >= EngineVersion::UE4_25 && stats ? 32 : 24;

		return layout;
	}
};
