#include "Core/System/MemoryProvider.hpp"

#include "Core/Base/Logger.hpp"
#include "Core/Base/Platform.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <span>

#if UEDUMPER_WINDOWS
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace
{
	constexpr uint32_t protocolVersion = 1;
	constexpr uint32_t modulesCapability = 1 << 0;
	constexpr uint32_t regionsCapability = 1 << 1;
	constexpr uint32_t writeCapability = 1 << 2;
	constexpr uint32_t findOffsetsCapability = 1 << 3;

	constexpr uint8_t helloOpcode = 0x01;
	constexpr uint8_t listProcessesOpcode = 0x02;
	constexpr uint8_t attachOpcode = 0x03;
	constexpr uint8_t modulesOpcode = 0x04;
	constexpr uint8_t regionsOpcode = 0x05;
	constexpr uint8_t readOpcode = 0x06;
	constexpr uint8_t writeOpcode = 0x07;
	constexpr uint8_t findOffsetsOpcode = 0x08;

	constexpr uint8_t okStatus = 0;
	constexpr uint8_t notFoundStatus = 1;
	constexpr uint8_t accessDeniedStatus = 2;
	constexpr uint8_t noMainModuleStatus = 3;

	constexpr uint64_t pageSize = 0x1000;
	constexpr uint64_t pageMask = ~(pageSize - 1);
	constexpr size_t maximumCachedPages = 32768;
	constexpr uint64_t readAheadSize = 0x10000;
	constexpr size_t uncachedReadSize = 0x10000;
	constexpr size_t pagesPerBatch = 1024;
	constexpr uint32_t maximumResponseSize = 0x40000000;
	constexpr auto pageLifetime = std::chrono::milliseconds(100);
	constexpr auto prefetchedPageLifetime = std::chrono::seconds(2);

#if UEDUMPER_WINDOWS
	constexpr int sendFlags = 0;
#else
	constexpr int sendFlags = MSG_NOSIGNAL;
#endif

	std::mutex activeMutex;
	std::shared_ptr<MemoryProvider> activeProvider;

	class ByteWriter
	{
	public:
		template <typename T>
		void Put(const T value)
		{
			const auto* valueBytes = reinterpret_cast<const std::byte*>(&value);
			bytes.insert(bytes.end(), valueBytes, valueBytes + sizeof(T));
		}

		std::vector<std::byte> bytes;
	};

	class ByteReader
	{
	public:
		explicit ByteReader(const std::span<const std::byte> source) : source(source) {}

		template <typename T>
		T Get()
		{
			T value{};

			if (offset + sizeof(T) > source.size())
			{
				failed = true;
				return value;
			}

			std::memcpy(&value, source.data() + offset, sizeof(T));
			offset += sizeof(T);

			return value;
		}

		std::string String()
		{
			const auto length = Get<uint16_t>();

			if (failed || offset + length > source.size())
			{
				failed = true;
				return {};
			}

			std::string text(reinterpret_cast<const char*>(source.data() + offset), length);
			offset += length;

			return text;
		}

		std::span<const std::byte> Bytes(const size_t size)
		{
			if (offset + size > source.size())
			{
				failed = true;
				return {};
			}

			const auto bytes = source.subspan(offset, size);
			offset += size;

			return bytes;
		}

		[[nodiscard]] bool Failed() const { return failed; }

	private:
		std::span<const std::byte> source;
		size_t offset = 0;
		bool failed = false;
	};

	bool SendAll(const intptr_t socketHandle, const std::byte* bytes, size_t size)
	{
		while (size > 0)
		{
			const auto chunk = static_cast<int>(std::min<size_t>(size, 0x100000));
			const auto sent = send(static_cast<decltype(socket(0, 0, 0))>(socketHandle), reinterpret_cast<const char*>(bytes), chunk, sendFlags);

			if (sent <= 0)
				return false;

			bytes += sent;
			size -= static_cast<size_t>(sent);
		}

		return true;
	}

	bool ReceiveAll(const intptr_t socketHandle, std::byte* bytes, size_t size)
	{
		while (size > 0)
		{
			const auto chunk = static_cast<int>(std::min<size_t>(size, 0x100000));
			const auto received = recv(static_cast<decltype(socket(0, 0, 0))>(socketHandle), reinterpret_cast<char*>(bytes), chunk, 0);

			if (received <= 0)
				return false;

			bytes += received;
			size -= static_cast<size_t>(received);
		}

		return true;
	}

	void CloseSocket(const intptr_t socketHandle)
	{
#if UEDUMPER_WINDOWS
		closesocket(static_cast<SOCKET>(socketHandle));
#else
		close(static_cast<int>(socketHandle));
#endif
	}

	bool StartSockets()
	{
#if UEDUMPER_WINDOWS
		static const bool started = []
		{
			WSADATA socketData{};
			return WSAStartup(MAKEWORD(2, 2), &socketData) == 0;
		}();

		return started;
#else
		return true;
#endif
	}

	AttachError AttachErrorFor(const uint8_t status)
	{
		switch (status)
		{
		case notFoundStatus: return AttachError::NotFound;
		case accessDeniedStatus: return AttachError::AccessDenied;
		case noMainModuleStatus: return AttachError::NoMainModule;
		default: return AttachError::NotFound;
		}
	}

	const char* OpcodeName(const uint8_t opcode)
	{
		switch (opcode)
		{
		case helloOpcode: return "Hello";
		case listProcessesOpcode: return "List processes";
		case attachOpcode: return "Attach";
		case modulesOpcode: return "Modules";
		case regionsOpcode: return "Regions";
		case readOpcode: return "Read";
		case writeOpcode: return "Write";
		case findOffsetsOpcode: return "Find offsets";
		default: return "an unknown request";
		}
	}
}

bool MemoryProvider::Configure(const std::string& endpoint)
{
	std::lock_guard lock(activeMutex);

	if (endpoint.empty())
	{
		activeProvider.reset();
		return true;
	}

	const auto separator = endpoint.rfind(':');
	const std::string host = separator == std::string::npos ? std::string("127.0.0.1") : endpoint.substr(0, separator);
	const std::string portText = separator == std::string::npos ? endpoint : endpoint.substr(separator + 1);

	uint16_t port = 0;
	const auto [end, error] = std::from_chars(portText.data(), portText.data() + portText.size(), port);

	if (host.empty() || error != std::errc() || end != portText.data() + portText.size() || port == 0)
	{
		Logger::Log(LogLevel::Error, "MEMORY", "\"%s\" isn't a memory provider address, use host:port such as 127.0.0.1:7878", endpoint.c_str());
		activeProvider.reset();
		return false;
	}

	activeProvider = std::make_shared<MemoryProvider>(host, port);

	Logger::Log(LogLevel::Info, "MEMORY", "Using the memory provider at %s:%u", host.c_str(), port);
	return true;
}

std::shared_ptr<MemoryProvider> MemoryProvider::Active()
{
	std::lock_guard lock(activeMutex);

	return activeProvider;
}

MemoryProvider::MemoryProvider(std::string host, const uint16_t port) : host(std::move(host)), port(port) {}

MemoryProvider::~MemoryProvider()
{
	Disconnect();
}

bool MemoryProvider::Connect()
{
	if (socketHandle >= 0)
		return true;

	if (!StartSockets())
		return false;

	addrinfo hints{};
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_protocol = IPPROTO_TCP;

	addrinfo* addresses = nullptr;
	const auto portText = std::to_string(port);

	if (getaddrinfo(host.c_str(), portText.c_str(), &hints, &addresses) != 0 || !addresses)
	{
		if (!reportedFailure)
			Logger::Log(LogLevel::Error, "MEMORY", "Couldn't resolve the memory provider host %s", host.c_str());

		reportedFailure = true;
		return false;
	}

	for (const auto* address = addresses; address && socketHandle < 0; address = address->ai_next)
	{
		const auto candidate = socket(address->ai_family, address->ai_socktype, address->ai_protocol);

		if (static_cast<intptr_t>(candidate) < 0)
			continue;

		if (connect(candidate, address->ai_addr, static_cast<int>(address->ai_addrlen)) != 0)
		{
			CloseSocket(static_cast<intptr_t>(candidate));
			continue;
		}

		const int noDelay = 1;
		setsockopt(candidate, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));

		socketHandle = static_cast<intptr_t>(candidate);
	}

	freeaddrinfo(addresses);

	if (socketHandle < 0)
	{
		if (!reportedFailure)
			Logger::Log(LogLevel::Error, "MEMORY", "Couldn't connect to the memory provider at %s:%u", host.c_str(), port);

		reportedFailure = true;
		return false;
	}

	ByteWriter hello;
	hello.Put<uint32_t>(protocolVersion);

	const auto response = Exchange(helloOpcode, hello.bytes);

	if (!response || response->status != okStatus)
	{
		Logger::Log(LogLevel::Error, "MEMORY", "The memory provider at %s:%u didn't answer Hello", host.c_str(), port);
		Disconnect();
		reportedFailure = true;
		return false;
	}

	ByteReader reader(response->body);
	const auto version = reader.Get<uint32_t>();
	capabilities = reader.Get<uint32_t>();

	if (reader.Failed() || version != protocolVersion)
	{
		Logger::Log(LogLevel::Error, "MEMORY", "The memory provider speaks protocol version %u, UEDumper needs %u", version, protocolVersion);
		Disconnect();
		reportedFailure = true;
		return false;
	}

	Logger::Log(LogLevel::Info, "MEMORY", "Connected to the memory provider at %s:%u (modules %s, regions %s, write %s, finds offsets %s)", host.c_str(), port, capabilities & modulesCapability ? "yes" : "no",
		capabilities & regionsCapability ? "yes" : "no", capabilities & writeCapability ? "yes" : "no", capabilities & findOffsetsCapability ? "yes" : "no");

	reportedFailure = false;
	return true;
}

void MemoryProvider::Disconnect()
{
	if (socketHandle >= 0)
		CloseSocket(socketHandle);

	socketHandle = -1;
	attachedProcessId = 0;
	pages.clear();
}

std::optional<MemoryProvider::Response> MemoryProvider::Exchange(const uint8_t opcode, const std::vector<std::byte>& body)
{
	if (socketHandle < 0)
		return std::nullopt;

	ByteWriter request;
	request.Put<uint32_t>(static_cast<uint32_t>(body.size() + 1));
	request.Put<uint8_t>(opcode);
	request.bytes.insert(request.bytes.end(), body.begin(), body.end());

	if (!SendAll(socketHandle, request.bytes.data(), request.bytes.size()))
	{
		Logger::Log(LogLevel::Error, "MEMORY", "The memory provider at %s:%u closed the connection before receiving %s", host.c_str(), port, OpcodeName(opcode));
		Disconnect();
		return std::nullopt;
	}

	uint32_t responseLength = 0;

	if (!ReceiveAll(socketHandle, reinterpret_cast<std::byte*>(&responseLength), sizeof(responseLength)))
	{
		Logger::Log(LogLevel::Error, "MEMORY", "The memory provider at %s:%u closed the connection while handling %s", host.c_str(), port, OpcodeName(opcode));
		Disconnect();
		return std::nullopt;
	}

	if (responseLength == 0 || responseLength > maximumResponseSize)
	{
		Logger::Log(LogLevel::Error, "MEMORY", "The memory provider at %s:%u answered %s with an invalid length of %u bytes", host.c_str(), port, OpcodeName(opcode), responseLength);
		Disconnect();
		return std::nullopt;
	}

	std::vector<std::byte> payload(responseLength);

	if (!ReceiveAll(socketHandle, payload.data(), payload.size()))
	{
		Logger::Log(LogLevel::Error, "MEMORY", "The memory provider at %s:%u closed the connection in the middle of its %s response", host.c_str(), port, OpcodeName(opcode));
		Disconnect();
		return std::nullopt;
	}

	Response response;
	response.status = static_cast<uint8_t>(payload.front());
	response.body.assign(payload.begin() + 1, payload.end());

	return response;
}

bool MemoryProvider::EnsureAttached(const uint32_t processId)
{
	if (!processId || attachedProcessId == processId)
		return true;

	ByteWriter request;
	request.Put<uint32_t>(processId);

	const auto response = Exchange(attachOpcode, request.bytes);

	if (!response || response->status != okStatus)
		return false;

	if (attachedProcessId != processId)
		pages.clear();

	attachedProcessId = processId;
	return true;
}

std::optional<MemoryProvider::Response> MemoryProvider::Call(const uint8_t opcode, const std::vector<std::byte>& body, const uint32_t processId)
{
	for (int attempt = 0; attempt < 2; attempt++)
	{
		if (!Connect() || !EnsureAttached(processId))
			continue;

		if (auto response = Exchange(opcode, body))
			return response;
	}

	return std::nullopt;
}

std::vector<RunningProcess> MemoryProvider::ListProcesses()
{
	std::lock_guard lock(mutex);

	const auto response = Call(listProcessesOpcode, {}, 0);
	if (!response || response->status != okStatus)
		return {};

	ByteReader reader(response->body);
	const auto count = reader.Get<uint32_t>();

	std::vector<RunningProcess> processes;

	for (uint32_t index = 0; index < count && !reader.Failed(); index++)
	{
		RunningProcess process;
		process.processId = reader.Get<uint32_t>();
		process.threadCount = static_cast<int>(reader.Get<uint32_t>());
		process.name = reader.String();

		if (!reader.Failed())
			processes.push_back(std::move(process));
	}

	return processes;
}

std::expected<ProviderAttachment, AttachError> MemoryProvider::Attach(const uint32_t processId)
{
	std::lock_guard lock(mutex);

	ByteWriter request;
	request.Put<uint32_t>(processId);

	const auto response = Call(attachOpcode, request.bytes, 0);
	if (!response)
		return std::unexpected(AttachError::NotFound);

	if (response->status != okStatus)
		return std::unexpected(AttachErrorFor(response->status));

	ByteReader reader(response->body);

	ProviderAttachment attachment;
	attachment.processName = reader.String();
	attachment.mainModule.name = reader.String();
	attachment.mainModule.path = reader.String();
	attachment.mainModule.baseAddress = reader.Get<uint64_t>();
	attachment.mainModule.size = reader.Get<uint64_t>();

	if (reader.Failed() || !attachment.mainModule.baseAddress)
		return std::unexpected(AttachError::NoMainModule);

	if (attachedProcessId != processId)
		pages.clear();

	attachedProcessId = processId;

	return attachment;
}

std::optional<std::vector<Module>> MemoryProvider::Modules(const uint32_t processId)
{
	std::lock_guard lock(mutex);

	if (!Connect() || !(capabilities & modulesCapability))
		return std::nullopt;

	const auto response = Call(modulesOpcode, {}, processId);
	if (!response || response->status != okStatus)
		return std::nullopt;

	ByteReader reader(response->body);
	const auto count = reader.Get<uint32_t>();

	std::vector<Module> modules;

	for (uint32_t index = 0; index < count && !reader.Failed(); index++)
	{
		Module module;
		module.name = reader.String();
		module.path = reader.String();
		module.baseAddress = reader.Get<uint64_t>();
		module.size = reader.Get<uint64_t>();

		if (!reader.Failed())
			modules.push_back(std::move(module));
	}

	return modules;
}

std::optional<std::vector<MemoryRegion>> MemoryProvider::Regions(const uint32_t processId)
{
	std::lock_guard lock(mutex);

	if (!Connect() || !(capabilities & regionsCapability))
		return std::nullopt;

	const auto response = Call(regionsOpcode, {}, processId);
	if (!response || response->status != okStatus)
		return std::nullopt;

	ByteReader reader(response->body);
	const auto count = reader.Get<uint32_t>();

	std::vector<MemoryRegion> regions;

	for (uint32_t index = 0; index < count && !reader.Failed(); index++)
	{
		MemoryRegion region;
		region.baseAddress = reader.Get<uint64_t>();
		region.size = reader.Get<uint64_t>();
		region.protection = reader.String();
		region.path = reader.String();

		if (!reader.Failed())
			regions.push_back(std::move(region));
	}

	return regions;
}

std::optional<ProviderOffsets> MemoryProvider::FindOffsets(const uint32_t processId)
{
	std::lock_guard lock(mutex);

	if (!Connect() || !(capabilities & findOffsetsCapability))
		return std::nullopt;

	const auto response = Call(findOffsetsOpcode, {}, processId);
	if (!response || response->status != okStatus)
		return std::nullopt;

	ByteReader reader(response->body);

	ProviderOffsets offsets;
	offsets.engineVersion = reader.String();

	const auto foundCount = reader.Get<uint32_t>();

	for (uint32_t index = 0; index < foundCount && !reader.Failed(); index++)
	{
		ProviderOffset found;
		found.name = reader.String();
		found.module = reader.String();
		found.rva = reader.Get<uint64_t>();
		found.vtableIndex = reader.Get<int32_t>();
		found.method = reader.String();

		offsets.found.push_back(std::move(found));
	}

	const auto failureCount = reader.Get<uint32_t>();

	for (uint32_t index = 0; index < failureCount && !reader.Failed(); index++)
		offsets.failures.push_back(reader.String());

	if (reader.Failed())
		return std::nullopt;

	return offsets;
}

std::optional<std::vector<std::optional<std::vector<std::byte>>>> MemoryProvider::ReadEntries(const uint32_t processId, const std::vector<ReadEntry>& entries)
{
	ByteWriter request;
	request.Put<uint32_t>(static_cast<uint32_t>(entries.size()));

	for (const auto& entry : entries)
	{
		request.Put<uint64_t>(entry.address);
		request.Put<uint32_t>(entry.size);
	}

	const auto response = Call(readOpcode, request.bytes, processId);
	if (!response || response->status != okStatus)
		return std::nullopt;

	ByteReader reader(response->body);
	std::vector<std::optional<std::vector<std::byte>>> results;

	for (const auto& entry : entries)
	{
		const auto readOk = reader.Get<uint8_t>();

		if (reader.Failed())
			return std::nullopt;

		if (!readOk)
		{
			results.emplace_back();
			continue;
		}

		const auto bytes = reader.Bytes(entry.size);

		if (reader.Failed())
			return std::nullopt;

		results.emplace_back(std::vector<std::byte>(bytes.begin(), bytes.end()));
	}

	return results;
}

bool MemoryProvider::ReadUncached(const uint32_t processId, const uint64_t address, std::byte* buffer, const size_t size)
{
	const auto whole = ReadEntries(processId, { { address, static_cast<uint32_t>(size) } });

	if (whole && whole->front())
	{
		std::memcpy(buffer, whole->front()->data(), size);
		return true;
	}

	bool complete = true;
	size_t done = 0;

	while (done < size)
	{
		std::vector<ReadEntry> entries;
		std::vector<size_t> entryOffsets;

		for (size_t offset = done; offset < size && entries.size() < pagesPerBatch;)
		{
			const uint64_t current = address + offset;
			const size_t chunk = std::min<size_t>(size - offset, pageSize - (current & (pageSize - 1)));

			entries.push_back({ current, static_cast<uint32_t>(chunk) });
			entryOffsets.push_back(offset);
			offset += chunk;
		}

		const auto results = ReadEntries(processId, entries);

		for (size_t index = 0; index < entries.size(); index++)
		{
			auto* destination = buffer + entryOffsets[index];
			const auto& result = results ? (*results)[index] : std::nullopt;

			if (result)
				std::memcpy(destination, result->data(), entries[index].size);
			else
			{
				std::memset(destination, 0, entries[index].size);
				complete = false;
			}
		}

		done = entryOffsets.back() + entries.back().size;
	}

	return complete;
}

void MemoryProvider::LoadPages(const uint32_t processId, const std::vector<ReadEntry>& missingPages, const Clock::duration lifetime)
{
	const auto results = ReadEntries(processId, missingPages);
	const auto expiryTime = Clock::now() + lifetime;

	for (size_t index = 0; index < missingPages.size(); index++)
	{
		auto& page = pages[missingPages[index].address];
		const auto& result = results ? (*results)[index] : std::nullopt;

		page.readable = result.has_value();
		page.expiryTime = expiryTime;

		if (result)
			std::memcpy(page.bytes.data(), result->data(), pageSize);
	}
}

void MemoryProvider::HoldPages()
{
	std::lock_guard lock(mutex);

	if (pageHoldDepth++ == 0)
		pages.clear();
}

void MemoryProvider::ReleasePages()
{
	std::lock_guard lock(mutex);

	pageHoldDepth--;
}

bool MemoryProvider::IsFresh(const CachedPage& page, const Clock::time_point now) const
{
	return pageHoldDepth > 0 || now <= page.expiryTime;
}

void MemoryProvider::Prefetch(const uint32_t processId, const std::span<const uint64_t> addresses, const size_t size)
{
	if (size == 0)
		return;

	std::lock_guard lock(mutex);

	const auto now = Clock::now();

	std::vector<uint64_t> wantedPages;

	for (const uint64_t address : addresses)
	{
		if (address == 0 || address + size < address)
			continue;

		for (uint64_t page = address & pageMask; page < address + size; page += pageSize)
			wantedPages.push_back(page);
	}

	std::ranges::sort(wantedPages);

	const auto duplicates = std::ranges::unique(wantedPages);
	wantedPages.erase(duplicates.begin(), duplicates.end());

	std::vector<ReadEntry> missingPages;

	for (const uint64_t page : wantedPages)
	{
		const auto cached = pages.find(page);

		if (cached == pages.end() || !IsFresh(cached->second, now))
			missingPages.push_back({ page, static_cast<uint32_t>(pageSize) });
	}

	if (missingPages.size() > maximumCachedPages)
		missingPages.resize(maximumCachedPages);

	if (pages.size() + missingPages.size() > maximumCachedPages)
		pages.clear();

	for (size_t first = 0; first < missingPages.size(); first += pagesPerBatch)
	{
		const auto batchBegin = missingPages.begin() + static_cast<std::ptrdiff_t>(first);
		const auto batchSize = static_cast<std::ptrdiff_t>(std::min(pagesPerBatch, missingPages.size() - first));

		LoadPages(processId, { batchBegin, batchBegin + batchSize }, prefetchedPageLifetime);
	}
}

bool MemoryProvider::Read(const uint32_t processId, const uint64_t address, void* buffer, const size_t size)
{
	if (size == 0)
		return true;

	constexpr uint64_t unmappedStart = ~(readAheadSize - 1);

	if (address >= unmappedStart || size > unmappedStart - address)
	{
		std::memset(buffer, 0, size);
		return false;
	}

	std::lock_guard lock(mutex);

	auto* bytes = static_cast<std::byte*>(buffer);

	if (size > uncachedReadSize)
		return ReadUncached(processId, address, bytes, size);

	const auto now = Clock::now();
	const uint64_t firstPage = address & pageMask;
	const uint64_t lastPage = (address + size - 1) & pageMask;

	std::vector<ReadEntry> missingPages;

	const auto addMissingPages = [&](const uint64_t first, const uint64_t last)
	{
		for (uint64_t page = first; page <= last; page += pageSize)
		{
			const auto cached = pages.find(page);

			if (cached == pages.end() || !IsFresh(cached->second, now))
				missingPages.push_back({ page, static_cast<uint32_t>(pageSize) });
		}
	};

	addMissingPages(firstPage, lastPage);

	if (!missingPages.empty() && pageHoldDepth > 0)
	{
		missingPages.clear();
		addMissingPages(firstPage & ~(readAheadSize - 1), lastPage | (readAheadSize - pageSize));
	}

	if (!missingPages.empty())
	{
		if (pages.size() + missingPages.size() > maximumCachedPages)
			pages.clear();

		LoadPages(processId, missingPages, pageLifetime);
	}

	bool complete = true;

	for (uint64_t page = firstPage; page <= lastPage; page += pageSize)
	{
		const auto& cached = pages[page];

		const uint64_t copyStart = std::max(address, page);
		const uint64_t copyEnd = std::min(address + size, page + pageSize);
		auto* destination = bytes + (copyStart - address);

		if (cached.readable)
			std::memcpy(destination, cached.bytes.data() + (copyStart - page), copyEnd - copyStart);
		else
		{
			std::memset(destination, 0, copyEnd - copyStart);
			complete = false;
		}
	}

	return complete;
}

bool MemoryProvider::Write(const uint32_t processId, const uint64_t address, const void* buffer, const size_t size)
{
	std::lock_guard lock(mutex);

	if (!Connect() || !(capabilities & writeCapability))
		return false;

	for (uint64_t page = address & pageMask; page < address + size; page += pageSize)
		pages.erase(page);

	ByteWriter request;
	request.Put<uint64_t>(address);
	request.Put<uint32_t>(static_cast<uint32_t>(size));

	const auto* sourceBytes = static_cast<const std::byte*>(buffer);
	request.bytes.insert(request.bytes.end(), sourceBytes, sourceBytes + size);

	const auto response = Call(writeOpcode, request.bytes, processId);

	return response && response->status == okStatus;
}
