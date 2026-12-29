#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

enum class Status : std::uint8_t
{
	Ok = 0,
	NotFound = 1,
	AccessDenied = 2,
	NoMainModule = 3,
	NotSupported = 4,
	Failed = 5,
};

struct ProcessEntry
{
	std::uint32_t processId = 0;
	std::uint32_t threadCount = 0;
	std::string name;
};

struct ModuleEntry
{
	std::string name;
	std::string path;
	std::uint64_t base = 0;
	std::uint64_t size = 0;
};

struct RegionEntry
{
	std::uint64_t base = 0;
	std::uint64_t size = 0;
	std::string protection;
	std::string path;
};

struct AttachResult
{
	std::string processName;
	ModuleEntry mainModule;
};

struct ReadRequest
{
	std::uint64_t address = 0;
	std::span<std::uint8_t> destination;
	bool ok = false;
};

class Backend
{
public:
	Backend() = default;
	~Backend();
	Backend(const Backend&) = delete;
	Backend& operator=(const Backend&) = delete;

	static bool initialize(std::span<char* const> options);
	static bool canWrite();
	static std::vector<ProcessEntry> listProcesses();

	Status attach(std::uint32_t processId, AttachResult& attachResult);
	void detach();
	bool isAttached() const;

	std::vector<ModuleEntry> modules() const;
	std::vector<RegionEntry> regions() const;
	void readBatch(std::span<ReadRequest> requests) const;
	bool write(std::uint64_t address, std::span<const std::uint8_t> source) const;

private:
	std::uint32_t attachedProcessId = 0;
	void* processHandle = nullptr;
	int memoryFile = -1;
	std::uint64_t directoryBase = 0;
};
