#include "Core/System/Process.hpp"

#include "Core/Base/Platform.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/System/MemoryProvider.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <filesystem>
#include <utility>

namespace
{
	constexpr uint16_t dosSignature = 0x5A4D;
	constexpr uint32_t elfSignature = 0x464C457F;
	constexpr uint64_t peHeaderOffsetField = 0x3C;
	constexpr uint64_t peSizeOfImageField = 0x50;
	constexpr uint64_t peMachineField = 0x4;
	constexpr uint16_t peMachineArm64 = 0xAA64;
	constexpr uint64_t elfMachineField = 0x12;
	constexpr uint16_t elfMachineArm64 = 183;
	constexpr uint64_t elfProgramHeaderOffsetField = 0x20;
	constexpr uint64_t elfProgramHeaderSizeField = 0x36;
	constexpr uint64_t elfProgramHeaderCountField = 0x38;
	constexpr uint64_t elfSegmentAddressField = 0x10;
	constexpr uint64_t elfSegmentMemorySizeField = 0x28;
	constexpr uint32_t elfLoadableSegment = 1;
	constexpr uint64_t elfSegmentFlagsField = 0x4;
	constexpr uint32_t elfExecutableFlag = 1;
}

std::vector<RunningProcess> Process::List()
{
	if (const auto memoryProvider = MemoryProvider::Active())
		return memoryProvider->ListProcesses();

	return NativeList();
}

uint32_t Process::Find(const std::string& processName)
{
	const auto memoryProvider = MemoryProvider::Active();

	if (!memoryProvider)
		return NativeFind(processName);

	const auto wantedName = TextHelpers::Lowercase(processName);

	for (const auto& running : memoryProvider->ListProcesses())
	{
		const auto runningName = TextHelpers::Lowercase(running.name);

		if (runningName == wantedName || TextHelpers::Lowercase(std::filesystem::path(running.name).stem().string()) == wantedName)
			return running.processId;
	}

	return 0;
}

std::expected<Process, AttachError> Process::Attach(const uint32_t processId)
{
	const auto memoryProvider = MemoryProvider::Active();

	if (!memoryProvider)
	{
		auto process = NativeAttach(processId);

		if (process)
			process->LoadGameModules();

		return process;
	}

	auto attachment = memoryProvider->Attach(processId);

	if (!attachment)
		return std::unexpected(attachment.error());

	Process process;
	process.processId = processId;
	process.processName = std::move(attachment->processName);
	process.mainImage = std::move(attachment->mainModule);
	process.provider = memoryProvider;

	if (!process.mainImage.size)
		process.mainImage.size = process.ReadImageSize(process.mainImage.baseAddress);

	process.LoadGameModules();

	return process;
}

std::vector<Module> Process::Modules() const
{
	if (!provider)
		return NativeModules();

	if (auto modules = provider->Modules(processId))
		return std::move(*modules);

	return { mainImage };
}

std::vector<MemoryRegion> Process::Regions() const
{
	auto regions = provider ? provider->Regions(processId) : NativeRegions();
	if (!regions)
		return { { mainImage.baseAddress, mainImage.size, "rw-", mainImage.path } };

	MarkExecutableSegments(*regions);

	return std::move(*regions);
}

namespace
{
	constexpr uint64_t cacheLineSize = 0x100;
	constexpr size_t maximumCachedLines = 0x80000;
}

struct Process::ReadCache
{
	std::mutex mutex;
	std::unordered_map<uint64_t, std::array<uint8_t, cacheLineSize>> lines;
};

bool Process::ReadDirect(const uint64_t address, void* buffer, const size_t size) const
{
	return provider ? provider->Read(processId, address, buffer, size) : NativeRead(address, buffer, size);
}

bool Process::Read(const uint64_t address, void* buffer, const size_t size) const
{
	const auto cache = readCache.load(std::memory_order_acquire);

	if (!cache || size == 0 || size > cacheLineSize * 2 || address + size < address)
		return ReadDirect(address, buffer, size);

	auto* output = static_cast<uint8_t*>(buffer);
	const uint64_t end = address + size;

	for (uint64_t lineStart = address & ~(cacheLineSize - 1); lineStart < end; lineStart += cacheLineSize)
	{
		const uint64_t copyStart = std::max(address, lineStart);
		const uint64_t copyEnd = std::min(end, lineStart + cacheLineSize);

		{
			const std::scoped_lock lock(cache->mutex);

			if (const auto found = cache->lines.find(lineStart); found != cache->lines.end())
			{
				std::memcpy(output + (copyStart - address), found->second.data() + (copyStart - lineStart), copyEnd - copyStart);
				continue;
			}
		}

		std::array<uint8_t, cacheLineSize> line{};

		if (!ReadDirect(lineStart, line.data(), line.size()))
			return ReadDirect(address, buffer, size);

		std::memcpy(output + (copyStart - address), line.data() + (copyStart - lineStart), copyEnd - copyStart);

		const std::scoped_lock lock(cache->mutex);

		if (cache->lines.size() >= maximumCachedLines)
			cache->lines.clear();

		cache->lines.emplace(lineStart, line);
	}

	return true;
}

bool Process::Write(const uint64_t address, const void* buffer, const size_t size) const
{
	if (const auto cache = readCache.load(std::memory_order_acquire))
	{
		const std::scoped_lock lock(cache->mutex);
		cache->lines.clear();
	}

	return provider ? provider->Write(processId, address, buffer, size) : NativeWrite(address, buffer, size);
}

void Process::Prefetch(const std::span<const uint64_t> addresses, const size_t size) const
{
	if (provider)
		provider->Prefetch(processId, addresses, size);
}

std::optional<ProviderOffsets> Process::FindOffsetsOnProvider() const
{
	return provider ? provider->FindOffsets(processId) : std::nullopt;
}

void Process::HoldProviderPages() const
{
	if (provider)
		provider->HoldPages();
}

void Process::ReleaseProviderPages() const
{
	if (provider)
		provider->ReleasePages();
}

void Process::BeginReadCache() const
{
	if (readCacheDepth.fetch_add(1) == 0)
		readCache.store(std::make_shared<ReadCache>(), std::memory_order_release);
}

void Process::EndReadCache() const
{
	if (readCacheDepth.fetch_sub(1) == 1)
		readCache.store(nullptr, std::memory_order_release);
}

const char* Process::Describe(const AttachError error)
{
	switch (error)
	{
	case AttachError::NotFound: return "The process isn't running.";
	case AttachError::AccessDenied:
		if (MemoryProvider::Active())
			return "The memory provider denied access to the process.";

#if UEDUMPER_WINDOWS
		return "Access denied. Run UEDumper as administrator.";
#else
		return "Access denied. Run UEDumper as root, grant it CAP_SYS_PTRACE (setcap cap_sys_ptrace=eip), or set "
			   "kernel.yama.ptrace_scope to 0.";
#endif
	case AttachError::NoMainModule: return "Couldn't find the game's main module.";
	}

	return "Couldn't attach to the process.";
}

Process::Process(Process&& other) noexcept
	: processId(std::exchange(other.processId, 0)), processName(std::move(other.processName)), mainImage(std::move(other.mainImage)), gameModules(std::move(other.gameModules)), arm64(other.arm64), handle(std::exchange(other.handle, -1)),
	  provider(std::move(other.provider)), readCache(other.readCache.exchange(nullptr)), readCacheDepth(other.readCacheDepth.exchange(0))
{
}

Process& Process::operator=(Process&& other) noexcept
{
	if (this == &other)
		return *this;

	Close();

	processId = std::exchange(other.processId, 0);
	processName = std::move(other.processName);
	mainImage = std::move(other.mainImage);
	gameModules = std::move(other.gameModules);
	arm64 = other.arm64;
	handle = std::exchange(other.handle, -1);
	provider = std::move(other.provider);
	readCache.store(other.readCache.exchange(nullptr));
	readCacheDepth.store(other.readCacheDepth.exchange(0));

	return *this;
}

Process::~Process()
{
	Close();
}

bool Process::IsInsideMainModule(const uint64_t address) const
{
	return address >= mainImage.baseAddress && address < mainImage.baseAddress + mainImage.size;
}

bool Process::IsInsideGameModule(const uint64_t address) const
{
	return GameModuleAt(address) != nullptr;
}

const Module* Process::GameModuleAt(const uint64_t address) const
{
	const auto after = std::ranges::upper_bound(gameModules, address, {}, &Module::baseAddress);
	if (after == gameModules.begin())
		return nullptr;

	const auto& module = *std::prev(after);

	return address < module.baseAddress + module.size ? &module : nullptr;
}

std::optional<Module> Process::FindModule(const std::string_view moduleName) const
{
	const auto wantedName = TextHelpers::Lowercase(std::string(moduleName));

	for (const auto& module : gameModules)
	{
		if (TextHelpers::Lowercase(module.name) == wantedName)
			return module;
	}

	for (auto& module : Modules())
	{
		if (TextHelpers::Lowercase(module.name) == wantedName)
			return std::move(module);
	}

	return std::nullopt;
}

void Process::LoadGameModules()
{
	gameModules = { mainImage };
	arm64 = ReadIsArm64(mainImage.baseAddress);

	const auto processFileName = TextHelpers::Lowercase(std::filesystem::path(processName).filename().string());
	const auto processStem = TextHelpers::Lowercase(std::filesystem::path(processName).stem().string());
	const auto targetPrefix = processStem.substr(0, processStem.find('-')) + "-";

	for (auto& module : Modules())
	{
		auto moduleStem = TextHelpers::Lowercase(std::filesystem::path(module.name).stem().string());

		if (moduleStem.starts_with("lib"))
			moduleStem.erase(0, 3);

		const bool overlapsMainImage = module.baseAddress < mainImage.baseAddress + mainImage.size && mainImage.baseAddress < module.baseAddress + module.size;
		const bool isMainFile = TextHelpers::Lowercase(module.name) == processFileName;

		if (!overlapsMainImage && !isMainFile && moduleStem.starts_with(targetPrefix))
			gameModules.push_back(std::move(module));
	}

	std::ranges::sort(gameModules, {}, &Module::baseAddress);
}

bool Process::ReadIsArm64(const uint64_t imageBase) const
{
	const auto signature = Read<uint32_t>(imageBase);

	if ((signature & 0xFFFF) == dosSignature)
	{
		const auto peHeaderOffset = Read<uint32_t>(imageBase + peHeaderOffsetField);

		return Read<uint16_t>(imageBase + peHeaderOffset + peMachineField) == peMachineArm64;
	}

	return signature == elfSignature && Read<uint16_t>(imageBase + elfMachineField) == elfMachineArm64;
}

void Process::MarkExecutableSegments(std::vector<MemoryRegion>& regions) const
{
	constexpr uint64_t pageMask = 0xFFF;

	const uint64_t imageBase = mainImage.baseAddress;

	if (!arm64 || Read<uint32_t>(imageBase) != elfSignature)
		return;

	const auto programHeaderOffset = Read<uint64_t>(imageBase + elfProgramHeaderOffsetField);
	const auto programHeaderSize = Read<uint16_t>(imageBase + elfProgramHeaderSizeField);
	const auto programHeaderCount = Read<uint16_t>(imageBase + elfProgramHeaderCountField);

	std::optional<uint64_t> firstLoadAddress;

	for (uint16_t index = 0; index < programHeaderCount; index++)
	{
		const uint64_t programHeader = imageBase + programHeaderOffset + static_cast<uint64_t>(index) * programHeaderSize;

		if (Read<uint32_t>(programHeader) != elfLoadableSegment)
			continue;

		const auto segmentAddress = Read<uint64_t>(programHeader + elfSegmentAddressField);

		if (!firstLoadAddress)
			firstLoadAddress = segmentAddress & ~pageMask;

		if (!(Read<uint32_t>(programHeader + elfSegmentFlagsField) & elfExecutableFlag))
			continue;

		const uint64_t segmentStart = imageBase + segmentAddress - *firstLoadAddress;
		const uint64_t segmentEnd = segmentStart + Read<uint64_t>(programHeader + elfSegmentMemorySizeField);

		for (auto& region : regions)
		{
			const bool insideSegment = region.baseAddress >= (segmentStart & ~pageMask) && region.baseAddress < segmentEnd;

			if (insideSegment && region.protection.size() >= 3 && region.protection[0] == 'r')
				region.protection[2] = 'x';
		}
	}
}

uint64_t Process::ReadImageSize(const uint64_t imageBase) const
{
	const auto signature = Read<uint32_t>(imageBase);

	if ((signature & 0xFFFF) == dosSignature)
	{
		const auto peHeaderOffset = Read<uint32_t>(imageBase + peHeaderOffsetField);

		return Read<uint32_t>(imageBase + peHeaderOffset + peSizeOfImageField);
	}

	if (signature != elfSignature)
		return 0;

	const auto programHeaderOffset = Read<uint64_t>(imageBase + elfProgramHeaderOffsetField);
	const auto programHeaderSize = Read<uint16_t>(imageBase + elfProgramHeaderSizeField);
	const auto programHeaderCount = Read<uint16_t>(imageBase + elfProgramHeaderCountField);

	uint64_t lowestAddress = UINT64_MAX;
	uint64_t highestAddress = 0;

	for (uint16_t index = 0; index < programHeaderCount; index++)
	{
		const uint64_t programHeader = imageBase + programHeaderOffset + static_cast<uint64_t>(index) * programHeaderSize;

		if (Read<uint32_t>(programHeader) != elfLoadableSegment)
			continue;

		const auto segmentAddress = Read<uint64_t>(programHeader + elfSegmentAddressField);
		const auto segmentMemorySize = Read<uint64_t>(programHeader + elfSegmentMemorySizeField);

		lowestAddress = std::min(lowestAddress, segmentAddress);
		highestAddress = std::max(highestAddress, segmentAddress + segmentMemorySize);
	}

	return highestAddress > lowestAddress ? highestAddress - lowestAddress : 0;
}
