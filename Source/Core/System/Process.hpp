#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class MemoryProvider;

struct Module
{
	std::string name;
	std::string path;
	uint64_t baseAddress = 0;
	uint64_t size = 0;
};

struct MemoryRegion
{
	uint64_t baseAddress = 0;
	uint64_t size = 0;
	std::string protection;
	std::string path;
};

struct ProviderOffset
{
	std::string name;
	std::string module;
	uint64_t rva = 0;
	int vtableIndex = -1;
	std::string method;
};

struct ProviderOffsets
{
	std::string engineVersion;
	std::vector<ProviderOffset> found;
	std::vector<std::string> failures;
};

struct RunningProcess
{
	uint32_t processId = 0;
	std::string name;
	int threadCount = 0;
	std::string mainThreadName;
	bool system = false;
};

enum class AttachError
{
	NotFound,
	AccessDenied,
	NoMainModule,
};

class Process
{
public:
	static std::vector<RunningProcess> List();

	static uint32_t Find(const std::string& processName);

	static std::expected<Process, AttachError> Attach(uint32_t processId);

	static const char* Describe(AttachError error);

	Process(Process&& other) noexcept;

	Process& operator=(Process&& other) noexcept;

	Process(const Process&) = delete;

	Process& operator=(const Process&) = delete;

	~Process();

	uint32_t Id() const { return processId; }

	const std::string& Name() const { return processName; }

	const Module& MainModule() const { return mainImage; }

	bool IsArm64() const { return arm64; }

	bool IsInsideMainModule(uint64_t address) const;

	const std::vector<Module>& GameModules() const { return gameModules; }

	bool IsInsideGameModule(uint64_t address) const;

	const Module* GameModuleAt(uint64_t address) const;

	std::optional<Module> FindModule(std::string_view moduleName) const;

	std::vector<Module> Modules() const;

	std::vector<MemoryRegion> Regions() const;

	bool Read(uint64_t address, void* buffer, size_t size) const;

	bool Write(uint64_t address, const void* buffer, size_t size) const;

	void Prefetch(std::span<const uint64_t> addresses, size_t size) const;

	void BeginReadCache() const;

	void EndReadCache() const;

	std::optional<ProviderOffsets> FindOffsetsOnProvider() const;

	void HoldProviderPages() const;

	void ReleaseProviderPages() const;

	template <typename T>
	T Read(const uint64_t address) const
	{
		T value{};
		Read(address, &value, sizeof(T));

		return value;
	}

	template <typename T>
	bool Write(const uint64_t address, const T& value) const
	{
		return Write(address, &value, sizeof(T));
	}

private:
	struct ReadCache;

	Process() = default;

	bool ReadDirect(uint64_t address, void* buffer, size_t size) const;

	static std::vector<RunningProcess> NativeList();

	static uint32_t NativeFind(const std::string& processName);

	static std::expected<Process, AttachError> NativeAttach(uint32_t processId);

	std::vector<Module> NativeModules() const;

	std::vector<MemoryRegion> NativeRegions() const;

	bool NativeRead(uint64_t address, void* buffer, size_t size) const;

	bool NativeWrite(uint64_t address, const void* buffer, size_t size) const;

	void Close();

	void LoadGameModules();

	uint64_t ReadImageSize(uint64_t imageBase) const;

	bool ReadIsArm64(uint64_t imageBase) const;

	void MarkExecutableSegments(std::vector<MemoryRegion>& regions) const;

	uint32_t processId = 0;
	std::string processName;
	Module mainImage;
	std::vector<Module> gameModules;
	bool arm64 = false;
	intptr_t handle = -1;
	std::shared_ptr<MemoryProvider> provider;
	mutable std::atomic<std::shared_ptr<ReadCache>> readCache;
	mutable std::atomic<int> readCacheDepth = 0;
};

class ProviderPageHold
{
public:
	explicit ProviderPageHold(const Process& process) : process(process) { process.HoldProviderPages(); }

	ProviderPageHold(const ProviderPageHold&) = delete;

	ProviderPageHold& operator=(const ProviderPageHold&) = delete;

	~ProviderPageHold() { process.ReleaseProviderPages(); }

private:
	const Process& process;
};
