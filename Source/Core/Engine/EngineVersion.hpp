#pragma once

#include <optional>
#include <string_view>

enum class EngineVersion
{
	UE4_00,
	UE4_01,
	UE4_02,
	UE4_03,
	UE4_04,
	UE4_05,
	UE4_06,
	UE4_07,
	UE4_08,
	UE4_09,
	UE4_10,
	UE4_11,
	UE4_12,
	UE4_13,
	UE4_14,
	UE4_15,
	UE4_16,
	UE4_17,
	UE4_18,
	UE4_19,
	UE4_20,
	UE4_21,
	UE4_22,
	UE4_23,
	UE4_24,
	UE4_25,
	UE4_26,
	UE4_27,
	UE5_00,
	UE5_01,
	UE5_02,
	UE5_03,
	UE5_04,
	UE5_05,
	UE5_06,
	UE5_07,
	UE5_08,
	UE5_09,
	UE6_00,
};

std::string_view EngineVersionName(EngineVersion version);

std::optional<EngineVersion> ParseEngineVersion(std::string_view text);
