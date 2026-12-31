#pragma once

#include "Core/Engine/EngineVersion.hpp"

#include <array>
#include <optional>
#include <string_view>
#include <utility>

enum class NamePoolKind
{
	Pool,
	LegacyFlat,
	LegacyChunked,
	LegacyChunkTable,
	LegacyOffsets,
};

inline constexpr std::array<std::pair<NamePoolKind, std::string_view>, 5> namePoolKindNames{ {
	{ NamePoolKind::Pool, "pool" },
	{ NamePoolKind::LegacyFlat, "legacy-flat" },
	{ NamePoolKind::LegacyChunked, "legacy-chunked" },
	{ NamePoolKind::LegacyChunkTable, "legacy-chunk-table" },
	{ NamePoolKind::LegacyOffsets, "legacy-offsets" },
} };

inline std::string_view NamePoolKindName(const NamePoolKind kind)
{
	for (const auto& [candidateKind, name] : namePoolKindNames)
	{
		if (candidateKind == kind)
			return name;
	}

	return "pool";
}

inline std::optional<NamePoolKind> ParseNamePoolKind(const std::string_view text)
{
	for (const auto& [kind, name] : namePoolKindNames)
	{
		if (name == text)
			return kind;
	}

	return std::nullopt;
}

struct NamePoolLayout
{
	NamePoolKind kind = NamePoolKind::Pool;
	int blocksOffset = 0x10;
	int entryHeaderOffset = 0;
	int lengthShift = 6;
	int entryStride = 2;
	int blockBits = 16;
	int legacyChunksOffset = 0;
	int legacyNameOffset = 0x10;
	int legacyHardcodedNames = 0;

	[[nodiscard]] bool IsLegacy() const { return kind != NamePoolKind::Pool; }

	static NamePoolLayout Default(const EngineVersion version, const bool casePreservingName)
	{
		NamePoolLayout layout;
		layout.kind = version >= EngineVersion::UE4_23 ? NamePoolKind::Pool : NamePoolKind::LegacyChunked;
		layout.legacyNameOffset = version == EngineVersion::UE4_22 ? 0xC : 0x10;

		if (casePreservingName)
		{
			layout.entryHeaderOffset = 4;
			layout.lengthShift = 1;
			layout.entryStride = 4;
		}

		return layout;
	}
};
