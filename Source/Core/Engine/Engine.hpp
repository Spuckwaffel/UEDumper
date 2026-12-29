#pragma once

#include "Core/Detection/OffsetFinder.hpp"
#include "Core/Engine/Decryption.hpp"
#include "Core/Engine/EngineConfig.hpp"
#include "Core/Layout/MemberOffsets.hpp"
#include "Core/NamePool/NamePool.hpp"
#include "Core/ObjectArray/ObjectArray.hpp"
#include "Core/System/Process.hpp"

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class UObject;
class UClass;

struct EngineSetup
{
	EngineConfig config;
	bool versionDetected = false;
	std::string step;
	std::filesystem::path configPath;
};

class Engine
{
public:
	static std::expected<std::unique_ptr<Engine>, std::string> Create(
		const Process& process, EngineConfig config, std::shared_ptr<Decryption> decryption = nullptr, std::optional<OffsetFinder::GlobalsSearch> providerSearch = std::nullopt, EngineSetup* setup = nullptr);

	Engine& operator=(const Engine&) = delete;

	[[nodiscard]] std::unique_ptr<Engine> Copy() const;

	[[nodiscard]] const Process& GetProcess() const { return process; }

	[[nodiscard]] const EngineConfig& Config() const { return config; }

	[[nodiscard]] const MemberOffsets& Offsets() const { return *offsets; }

	[[nodiscard]] NamePool& Names() { return names; }

	[[nodiscard]] const ObjectArray& Objects() const { return objects; }

	void RefreshObjects() { objects.Refresh(); }

	[[nodiscard]] const std::string& DetectionSummary() const { return detectionSummary; }

	[[nodiscard]] const std::vector<OffsetFinder::FoundOffset>& FoundOffsets() const { return foundOffsets; }

	[[nodiscard]] const std::vector<std::string>& OffsetFailures() const { return offsetFailures; }

	[[nodiscard]] const std::map<std::string, int>& MeasuredMembers() const { return measuredMembers; }

	[[nodiscard]] const std::vector<std::string>& NotFoundMembers() const { return notFoundMembers; }

	[[nodiscard]] int ProcessEventIndex() const { return processEventIndex; }

	[[nodiscard]] bool UsesFieldProperties() const { return config.features.fieldProperties; }

	[[nodiscard]] const Decryption* GetDecryption() const { return decryption.get(); }

	template <typename T>
	[[nodiscard]] T ReadMember(const uint64_t objectAddress, const int& offset) const
	{
		if (offset < 0)
			return T{};

		const uint64_t memberAddress = objectAddress + offset;
		const auto value = process.Read<T>(memberAddress);

		return decryption ? decryption->ApplyMember(offset, value, memberAddress) : value;
	}

	[[nodiscard]] uint64_t ReadPointerMember(const uint64_t objectAddress, const int& offset) const { return ReadMember<uint64_t>(objectAddress, offset); }

	[[nodiscard]] uint64_t Decrypt(const DecryptionPoint point, const uint64_t value, const uint64_t address) const { return decryption ? decryption->Apply(point, value, address) : value; }

	[[nodiscard]] FName ReadName(uint64_t address) const;

	[[nodiscard]] FName ReadName(uint64_t objectAddress, const int& offset) const;

	[[nodiscard]] FName DecodeName(const uint8_t* bytes, uint64_t address) const;

	[[nodiscard]] UObject ObjectAt(int32_t index);

	void ForEachObject(const std::function<void(const UObject& object)>& visit);

	[[nodiscard]] std::vector<UObject> FindObjectsNamed(std::string_view name);

	[[nodiscard]] bool HasCorePackage();

	[[nodiscard]] std::optional<UObject> FindObject(std::string_view fullName);

	[[nodiscard]] std::optional<UClass> FindClass(std::string_view className);

	[[nodiscard]] static std::optional<Module> OffsetModule(const Process& process, const OffsetLocation& offset);

	[[nodiscard]] static std::optional<uint64_t> ResolveOffset(const Process& process, const OffsetLocation& offset);

	[[nodiscard]] static uint64_t ResolveRva(const EngineConfig& config, const Process* process, const std::string& offsetName);

	[[nodiscard]] static bool IsOffsetSet(const EngineConfig& config, const std::string& name);

	[[nodiscard]] static std::optional<uint64_t> ResolveGlobal(const Process& process, const EngineConfig& config, const std::string& name, DecryptionPoint point, const Decryption* decryption);

private:
	[[nodiscard]] std::vector<uint64_t> ReadObjectAddresses();

	Engine(const Engine&) = default;

	Engine(const Process& process, EngineConfig config, MemberOffsets offsets, NamePool names, ObjectArray objects);

	const Process& process;
	EngineConfig config;
	std::shared_ptr<MemberOffsets> offsets;
	NamePool names;
	ObjectArray objects;
	std::string detectionSummary;
	std::vector<OffsetFinder::FoundOffset> foundOffsets;
	std::vector<std::string> offsetFailures;
	std::map<std::string, int> measuredMembers;
	std::vector<std::string> notFoundMembers;
	int processEventIndex = -1;
	std::shared_ptr<Decryption> decryption;
};

class EngineSnapshot
{
public:
	explicit EngineSnapshot(const Engine& engine);

	~EngineSnapshot();

	EngineSnapshot(const EngineSnapshot&) = delete;

	EngineSnapshot& operator=(const EngineSnapshot&) = delete;

private:
	const Engine& engine;
};
