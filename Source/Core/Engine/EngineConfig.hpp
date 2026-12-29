#pragma once

#include "Core/Engine/EngineVersion.hpp"
#include "Core/Layout/RecordBuilder.hpp"
#include "Core/NamePool/NameMap.hpp"
#include "Core/NamePool/NamePoolLayout.hpp"
#include "Core/ObjectArray/ObjectArrayLayout.hpp"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct EngineFeatures
{
	bool casePreservingName = false;
	bool outlineNumber = false;
	bool fastIsChildOf = true;
	bool editorOnlyData = false;
	bool eventGraphFastCalls = true;
	bool liveCoding = false;
	bool stats = false;
	bool shortPropertySizes = false;
	bool fieldProperties = true;
};

enum class OffsetResolve
{
	Direct,
	Relative,
};

struct OffsetLocation
{
	std::string name;
	std::string module;
	uint64_t rva = 0;
	std::string signature;
	OffsetResolve resolve = OffsetResolve::Relative;
	int displacementOffset = 3;
	int instructionSize = 7;
	int64_t add = 0;
	int64_t sub = 0;
	bool ignored = false;

	[[nodiscard]] bool IsSet() const { return rva != 0 || !signature.empty(); }
};

struct EngineConfig
{
	bool autoVersion = true;
	bool versionFound = true;
	bool detectionDone = false;
	EngineVersion version = EngineVersion::UE4_27;
	CompilerAbi abi = CompilerAbi::Msvc;
	EngineFeatures features;
	int processEventIndex = -1;
	int drawTransitionIndex = -1;

	std::vector<OffsetLocation> offsets;

	bool detectNamePool = true;
	NamePoolLayout namePool;

	bool detectObjectArray = true;
	ObjectArrayLayout objectArray;

	std::map<std::string, int> memberOffsetOverrides;

	std::map<std::string, int> measuredMemberOffsets;

	std::string decryptionScript;

	std::string nameMap;

	std::shared_ptr<const NameMap> nameMapEntries;

	static EngineConfig Default(EngineVersion version);

	static std::expected<EngineConfig, std::string> Load(const std::filesystem::path& path);

	[[nodiscard]] bool Save(const std::filesystem::path& path) const;

	static std::expected<EngineConfig, std::string> FromToml(std::string_view text);

	[[nodiscard]] std::string ToToml() const;

	[[nodiscard]] std::expected<EngineConfig, std::string> WithChanges(std::string_view text, const std::filesystem::path& configDirectory) const;

	[[nodiscard]] const OffsetLocation* FindOffset(const std::string& name) const;

	void SetOffsetRva(const std::string& name, uint64_t rva, const std::string& module = {});

	[[nodiscard]] bool IsOffsetIgnored(const std::string& name) const;

	[[nodiscard]] std::string VersionName() const { return autoVersion && !versionFound ? std::string("unknown") : std::string(EngineVersionName(version)); }
};
