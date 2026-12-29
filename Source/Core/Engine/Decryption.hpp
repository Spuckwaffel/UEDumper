#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class MemberOffsets;

enum class DecryptionPoint
{
	GObjectsAddress,
	GObjectsObjects,
	GObjectsChunk,
	GObjectsItem,
	GObjectsItemAddress,
	GObjectsNumElements,
	GObjectsMaxElements,
	GObjectsNumChunks,
	GObjectsMaxChunks,
	GNamesAddress,
	GNamesBlock,
	GNamesEntry,
	GNamesEntryAddress,
	FNameHeader,
	GWorld,
	GEngine,
	Count,
};

class Decryption
{
public:
	using ValueHook = std::function<uint64_t(uint64_t value, uint64_t address)>;

	using NameHook = std::function<std::string(std::string bytes, uint32_t index)>;

	using ResolveHook = std::function<std::optional<std::string>(uint32_t index)>;

	using CharacterHook = std::function<void(std::vector<uint64_t>& characters, const std::vector<uint64_t>& positions, uint64_t length, bool wide)>;

	using FindHook = std::function<std::optional<uint64_t>()>;

	using ExecLookup = std::function<std::optional<uint64_t>(uint64_t function, int funcOffset)>;

	struct ExecHook
	{
		std::string classPattern;
		int offset = -1;
		ExecLookup lookup;
	};

	static constexpr std::array<std::string_view, static_cast<size_t>(DecryptionPoint::Count)> pointNames{
		"GObjects.Address",
		"GObjects.Objects",
		"GObjects.Chunk",
		"GObjects.Item",
		"GObjects.ItemAddress",
		"GObjects.NumElements",
		"GObjects.MaxElements",
		"GObjects.NumChunks",
		"GObjects.MaxChunks",
		"GNames.Address",
		"GNames.Block",
		"GNames.Entry",
		"GNames.EntryAddress",
		"FName.Header",
		"GWorld",
		"GEngine",
	};

	static constexpr std::string_view nameEntryHook = "FName.Entry";

	static constexpr std::string_view resolveHookName = "GNames.Resolve";

	static constexpr std::string_view characterHookName = "FName.Character";

	static constexpr std::string_view boneTransformsAddressHook = "USkinnedMeshComponent.ComponentSpaceTransformsArray_Address";

	static constexpr std::string_view referenceSkeletonAddressHook = "USkeletalMesh.RefSkeleton_Address";

	static constexpr std::string_view relativeLocationPath = "USceneComponent.RelativeLocation";

	static constexpr std::string_view relativeLocationAddressHook = "USceneComponent.RelativeLocation_Address";

	static constexpr std::string_view componentToWorldPath = "USceneComponent.ComponentToWorld";

	static constexpr std::string_view componentToWorldAddressHook = "USceneComponent.ComponentToWorld_Address";

	static constexpr std::string_view playerNameHook = "APlayerState.GetPlayerName";

	static constexpr std::array<std::string_view, 7> objectHookNames{
		boneTransformsAddressHook,
		referenceSkeletonAddressHook,
		relativeLocationPath,
		relativeLocationAddressHook,
		componentToWorldPath,
		componentToWorldAddressHook,
		playerNameHook,
	};

	static constexpr std::array<std::string_view, 7> findHookNames{ "GNames", "GObjects", "GWorld", "GEngine", "ProcessEvent", "DrawTransition", "WorldSignificanceManagers" };

	[[nodiscard]] static bool IsMemberPathSyntax(std::string_view name);

	void SetHook(const std::string& name, ValueHook hook);

	void SetNameHook(NameHook hook);

	void SetResolveHook(ResolveHook hook);

	void SetCharacterHook(CharacterHook hook);

	[[nodiscard]] bool SetFindHook(const std::string& name, FindHook hook);

	void AddExecHook(ExecHook hook);

	[[nodiscard]] bool HasExecHooks() const { return !execHooks.empty(); }

	[[nodiscard]] const ExecHook* FindExecHook(std::string_view className) const;

	[[nodiscard]] std::vector<std::string> Bind(MemberOffsets& offsets);

	[[nodiscard]] std::vector<std::string> HookNames() const;

	[[nodiscard]] bool HasHook(const DecryptionPoint point) const { return static_cast<bool>(points[static_cast<size_t>(point)]); }

	[[nodiscard]] uint64_t Apply(const DecryptionPoint point, const uint64_t value, const uint64_t address) const
	{
		const auto& hook = points[static_cast<size_t>(point)];

		return hook ? hook(value, address) : value;
	}

	template <typename T>
	[[nodiscard]] T ApplyMember(const int& offsetField, T value, const uint64_t address) const
	{
		static_assert(sizeof(T) <= sizeof(uint64_t), "member hooks work on values of up to 8 bytes");

		if (memberHooks.empty())
			return value;

		const auto found = memberHooks.find(&offsetField);
		if (found == memberHooks.end())
			return value;

		uint64_t raw = 0;
		std::memcpy(&raw, &value, sizeof(T));

		raw = CallMemberHook(found->second, &offsetField, raw, address);
		std::memcpy(&value, &raw, sizeof(T));

		return value;
	}

	[[nodiscard]] bool HasAddressHook(std::string_view memberPath) const;

	[[nodiscard]] uint64_t LocateMember(std::string_view memberPath, uint64_t objectAddress) const;

	[[nodiscard]] bool HasMemberHook(std::string_view memberPath) const;

	void ApplyComponents(std::string_view memberPath, uint64_t address, std::span<uint8_t> bytes, int componentSize) const;

	[[nodiscard]] bool HasArrayHook(std::string_view memberPath) const;

	void ApplyArray(std::string_view memberPath, uint64_t address, int pointerSize, uint64_t& data, int32_t& count, int32_t& capacity) const;

	[[nodiscard]] bool HasNameHook() const { return static_cast<bool>(nameHook); }

	[[nodiscard]] std::string ApplyName(std::string bytes, const uint32_t index) const { return nameHook ? nameHook(std::move(bytes), index) : bytes; }

	[[nodiscard]] bool HasCharacterHook() const { return static_cast<bool>(characterHook); }

	void ApplyCharacters(std::vector<uint64_t>& characters, bool wide) const;

	void BeginMemoizing() const;

	void EndMemoizing() const;

	[[nodiscard]] std::optional<std::string> Resolve(const uint32_t index) const { return resolveHook ? resolveHook(index) : std::nullopt; }

	[[nodiscard]] bool HasFindHook(const std::string_view name) const { return findHooks.contains(name); }

	[[nodiscard]] std::optional<uint64_t> Find(std::string_view name) const;

private:
	struct MemoKey
	{
		const int* offsetField = nullptr;
		uint64_t value = 0;
		uint64_t address = 0;

		bool operator==(const MemoKey& other) const = default;
	};

	struct MemoKeyHash
	{
		size_t operator()(const MemoKey& key) const noexcept
		{
			const auto fieldBits = reinterpret_cast<uintptr_t>(key.offsetField);

			return std::hash<uint64_t>{}(key.value ^ (key.address * 0x9E3779B97F4A7C15ULL) ^ (fieldBits << 1));
		}
	};

	[[nodiscard]] const ValueHook* FindMemberHook(std::string_view memberPath, std::string_view suffix = {}) const;

	[[nodiscard]] uint64_t CallMemberHook(const ValueHook& hook, const int* offsetField, uint64_t value, uint64_t address) const;

	std::map<std::string, ValueHook> memberHooksByName;
	std::array<ValueHook, static_cast<size_t>(DecryptionPoint::Count)> points;
	std::unordered_map<const int*, ValueHook> memberHooks;
	NameHook nameHook;
	ResolveHook resolveHook;
	CharacterHook characterHook;
	std::map<std::string, FindHook, std::less<>> findHooks;
	std::vector<ExecHook> execHooks;
	mutable std::atomic<bool> memoizing = false;
	mutable int memoDepth = 0;
	mutable std::mutex memoMutex;
	mutable std::unordered_map<MemoKey, uint64_t, MemoKeyHash> memo;
	mutable std::unordered_map<uint64_t, uint64_t> characterMemo;
};
