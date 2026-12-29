#pragma once

#include "Core/System/Process.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

struct ProviderAttachment
{
	std::string processName;
	Module mainModule;
};

class MemoryProvider
{
public:
	static bool Configure(const std::string& endpoint);

	[[nodiscard]] static std::shared_ptr<MemoryProvider> Active();

	MemoryProvider(std::string host, uint16_t port);

	MemoryProvider(const MemoryProvider&) = delete;

	MemoryProvider& operator=(const MemoryProvider&) = delete;

	~MemoryProvider();

	[[nodiscard]] std::vector<RunningProcess> ListProcesses();

	[[nodiscard]] std::expected<ProviderAttachment, AttachError> Attach(uint32_t processId);

	[[nodiscard]] std::optional<std::vector<Module>> Modules(uint32_t processId);

	[[nodiscard]] std::optional<std::vector<MemoryRegion>> Regions(uint32_t processId);

	[[nodiscard]] std::optional<ProviderOffsets> FindOffsets(uint32_t processId);

	bool Read(uint32_t processId, uint64_t address, void* buffer, size_t size);

	void HoldPages();

	void ReleasePages();

	void Prefetch(uint32_t processId, std::span<const uint64_t> addresses, size_t size);

	bool Write(uint32_t processId, uint64_t address, const void* buffer, size_t size);

private:
	using Clock = std::chrono::steady_clock;

	struct Response
	{
		uint8_t status = 0;
		std::vector<std::byte> body;
	};

	struct CachedPage
	{
		std::array<std::byte, 0x1000> bytes{};
		bool readable = false;
		Clock::time_point expiryTime;
	};

	struct ReadEntry
	{
		uint64_t address = 0;
		uint32_t size = 0;
	};

	bool Connect();

	void Disconnect();

	std::optional<Response> Exchange(uint8_t opcode, const std::vector<std::byte>& body);

	std::optional<Response> Call(uint8_t opcode, const std::vector<std::byte>& body, uint32_t processId);

	bool EnsureAttached(uint32_t processId);

	std::optional<std::vector<std::optional<std::vector<std::byte>>>> ReadEntries(uint32_t processId, const std::vector<ReadEntry>& entries);

	[[nodiscard]] bool IsFresh(const CachedPage& page, Clock::time_point now) const;

	void LoadPages(uint32_t processId, const std::vector<ReadEntry>& missingPages, Clock::duration lifetime);

	bool ReadUncached(uint32_t processId, uint64_t address, std::byte* buffer, size_t size);

	std::string host;
	uint16_t port = 0;
	intptr_t socketHandle = -1;
	uint32_t capabilities = 0;
	uint32_t attachedProcessId = 0;
	bool reportedFailure = false;
	std::unordered_map<uint64_t, CachedPage> pages;
	int pageHoldDepth = 0;
	std::mutex mutex;
};
