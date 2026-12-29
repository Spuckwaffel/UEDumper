#pragma once

#include "Core/Engine/Decryption.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class Engine;

namespace OffsetFinder
{
	struct FoundOffset
	{
		std::string name;
		uint64_t rva = 0;
		std::string method;
		int vtableIndex = -1;
		std::string module;
		std::optional<uint64_t> pointerXorKey;
	};

	struct GlobalsSearch
	{
		std::vector<FoundOffset> found;
		std::vector<std::string> failures;
		std::map<std::string, int> memberOffsets;
		std::map<std::string, int> changedMemberOffsets;
		std::vector<std::string> notFoundMembers;
		std::optional<EngineVersion> version;
	};

	[[nodiscard]] GlobalsSearch FindGlobals(const Process& process, const Decryption* decryption, bool findGNames, bool findGObjects, uint64_t knownGNames, uint64_t knownGObjects);

	[[nodiscard]] std::optional<GlobalsSearch> FindOnProvider(const Process& process, const EngineConfig& config, const Decryption* decryption);

	[[nodiscard]] GlobalsSearch FindEngineOffsets(Engine& engine, bool findGWorld, bool findGEngine, bool findDrawTransition, bool findWorldSignificanceManagers);

	[[nodiscard]] std::vector<std::pair<uint64_t, uint64_t>> SignificanceMapWorlds(Engine& engine, uint64_t mapAddress);

	[[nodiscard]] std::expected<uint64_t, std::string> FindWithHook(const Process& process, const Decryption& decryption, const std::string& name);

	[[nodiscard]] FoundOffset FoundAt(const Process& process, std::string name, uint64_t address, std::string method, int vtableIndex = -1);

	void UpdatePointerXorKey(const Process& process, uint64_t gObjects, EngineConfig& config, const Decryption* decryption);

	void Apply(EngineConfig& config, const FoundOffset& found);

	[[nodiscard]] GlobalsSearch FindAll(const Process& process, const EngineConfig& config, const std::shared_ptr<Decryption>& decryption);
}
