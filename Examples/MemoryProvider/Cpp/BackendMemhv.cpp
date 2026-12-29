#include "Backend.hpp"
#include "WindowsQueries.hpp"

#include <windows.h>

#include <winternl.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <optional>

constexpr std::uint64_t HypercallMagic = 0xFEED3;
constexpr std::uint64_t PresenceAnswer = 0xDEAD;
constexpr std::uint64_t HypervisorMissing = 0xAABB;
constexpr std::uint64_t CommandNotSupported = 0xFFFF;
constexpr std::size_t MaxCopySize = 0x10000;

constexpr std::uint8_t HypercallCode[] = { 0x0F, 0x01, 0xD9, 0xC3 };
constexpr std::uint64_t HypercallInstructionSize = 3;

constexpr std::uint64_t ImageBaseOffset = 0x10;
constexpr std::uint64_t LoaderDataOffset = 0x18;
constexpr std::uint64_t LoadOrderListOffset = 0x10;
constexpr std::size_t MaxModules = 4096;

enum class Command : std::uint64_t
{
	CheckPresence = 1,
	GetProcess = 2,
	GetDirectoryBase = 3,
	CopyProcessMemory = 4,
};

struct CopyRequest
{
	std::uint64_t sourceDirectoryBase = 0;
	std::uint64_t sourceAddress = 0;
	std::uint64_t destinationDirectoryBase = 0;
	std::uint64_t destinationAddress = 0;
	std::uint64_t size = 0;
};

struct SharedMemory
{
	std::uint8_t buffer[MaxCopySize];
	CopyRequest request;
};

struct RemoteString
{
	std::uint16_t length = 0;
	std::uint16_t capacity = 0;
	std::uint32_t padding = 0;
	std::uint64_t address = 0;
};

struct LoaderEntry
{
	std::uint64_t nextEntry = 0;
	std::uint64_t otherLinks[5] = {};
	std::uint64_t base = 0;
	std::uint64_t entryPoint = 0;
	std::uint64_t imageSize = 0;
	RemoteString path;
	RemoteString name;
};

static_assert(sizeof(CopyRequest) == 0x28);
static_assert(sizeof(LoaderEntry) == 0x68);

static void* hypercallAddress = nullptr;
static SharedMemory* sharedMemory = nullptr;
static std::uint64_t ownDirectoryBase = 0;

static LONG CALLBACK skipMissingHypervisor(EXCEPTION_POINTERS* exception)
{
	if (exception->ExceptionRecord->ExceptionAddress != hypercallAddress)
		return EXCEPTION_CONTINUE_SEARCH;

	exception->ContextRecord->Rax = HypervisorMissing;
	exception->ContextRecord->Rip += HypercallInstructionSize;
	return EXCEPTION_CONTINUE_EXECUTION;
}

static std::uint64_t hypercall(Command command, std::uint64_t firstArgument = 0, std::uint64_t secondArgument = 0)
{
	using HypercallFunction = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);

	const auto function = reinterpret_cast<HypercallFunction>(hypercallAddress);
	return function(HypercallMagic, static_cast<std::uint64_t>(command), firstArgument, secondArgument);
}

static std::optional<std::uint64_t> findDirectoryBase(std::uint32_t processId)
{
	const auto isError = [](std::uint64_t result)
	{
		return result == 0 || result == HypervisorMissing || result == CommandNotSupported;
	};

	const std::uint64_t kernelProcess = hypercall(Command::GetProcess, processId);
	if (isError(kernelProcess))
		return std::nullopt;

	const std::uint64_t foundDirectoryBase = hypercall(Command::GetDirectoryBase, kernelProcess);
	if (isError(foundDirectoryBase))
		return std::nullopt;

	return foundDirectoryBase;
}

static bool readMemory(std::uint64_t sourceDirectoryBase, std::uint64_t address, std::span<std::uint8_t> destination)
{
	while (!destination.empty())
	{
		const std::size_t chunkSize = std::min(destination.size(), MaxCopySize - static_cast<std::size_t>(address % MaxCopySize));

		sharedMemory->request = {
			sourceDirectoryBase,
			address,
			ownDirectoryBase,
			reinterpret_cast<std::uint64_t>(sharedMemory->buffer),
			chunkSize,
		};

		if (hypercall(Command::CopyProcessMemory, reinterpret_cast<std::uint64_t>(&sharedMemory->request), ownDirectoryBase) != 0)
			return false;

		std::memcpy(destination.data(), sharedMemory->buffer, chunkSize);

		destination = destination.subspan(chunkSize);
		address += chunkSize;
	}

	return true;
}

template <typename Value>
static std::optional<Value> readValue(std::uint64_t sourceDirectoryBase, std::uint64_t address)
{
	Value value{};
	if (!readMemory(sourceDirectoryBase, address, { reinterpret_cast<std::uint8_t*>(&value), sizeof(value) }))
		return std::nullopt;

	return value;
}

static std::string readText(std::uint64_t sourceDirectoryBase, const RemoteString& text)
{
	std::wstring wideText(text.length / sizeof(wchar_t), L'\0');

	if (!readMemory(sourceDirectoryBase, text.address, { reinterpret_cast<std::uint8_t*>(wideText.data()), wideText.size() * sizeof(wchar_t) }))
		return {};

	return toUtf8(wideText.c_str());
}

static std::uint64_t findProcessEnvironment(HANDLE processHandle)
{
	using QueryFunction = NTSTATUS(NTAPI*)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);

	const auto queryProcess = reinterpret_cast<QueryFunction>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess")));
	if (!queryProcess)
		return 0;

	PROCESS_BASIC_INFORMATION information = {};
	if (queryProcess(processHandle, ProcessBasicInformation, &information, sizeof(information), nullptr) < 0)
		return 0;

	return reinterpret_cast<std::uint64_t>(information.PebBaseAddress);
}

Backend::~Backend()
{
	detach();
}

bool Backend::initialize(std::span<char* const> options)
{
	if (!options.empty())
	{
		std::fputs("this provider has no options\n", stderr);
		return false;
	}

	hypercallAddress = VirtualAlloc(nullptr, sizeof(HypercallCode), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	sharedMemory = static_cast<SharedMemory*>(VirtualAlloc(nullptr, sizeof(SharedMemory), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));

	if (!hypercallAddress || !sharedMemory || !VirtualLock(sharedMemory, sizeof(SharedMemory)))
	{
		std::fputs("cannot allocate the shared memory\n", stderr);
		return false;
	}

	std::memcpy(hypercallAddress, HypercallCode, sizeof(HypercallCode));

	DWORD previousProtection = 0;
	if (!VirtualProtect(hypercallAddress, sizeof(HypercallCode), PAGE_EXECUTE_READ, &previousProtection) || !AddVectoredExceptionHandler(0, skipMissingHypervisor))
	{
		std::fputs("cannot prepare the hypercall\n", stderr);
		return false;
	}

	if (hypercall(Command::CheckPresence) != PresenceAnswer)
	{
		std::fputs("memhv isn't running, load its driver first (https://github.com/SamuelTulach/memhv)\n", stderr);
		return false;
	}

	ownDirectoryBase = findDirectoryBase(GetCurrentProcessId()).value_or(0);
	if (!ownDirectoryBase)
	{
		std::fputs("memhv is running but didn't find this process\n", stderr);
		return false;
	}

	return true;
}

bool Backend::canWrite()
{
	return false;
}

std::vector<ProcessEntry> Backend::listProcesses()
{
	return runningProcesses();
}

Status Backend::attach(std::uint32_t processId, AttachResult& attachResult)
{
	detach();

	attachResult.processName = runningProcessName(processId);
	if (attachResult.processName.empty())
		return Status::NotFound;

	processHandle = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, processId);
	if (!processHandle)
		processHandle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);

	if (!processHandle)
		return Status::AccessDenied;

	directoryBase = findDirectoryBase(processId).value_or(0);
	if (!directoryBase)
	{
		detach();
		return Status::Failed;
	}

	attachedProcessId = processId;

	const std::uint64_t processEnvironment = findProcessEnvironment(processHandle);
	const std::uint64_t mainBase = readValue<std::uint64_t>(directoryBase, processEnvironment + ImageBaseOffset).value_or(0);

	if (!mainBase)
	{
		detach();
		return Status::NoMainModule;
	}

	attachResult.mainModule = { attachResult.processName, {}, mainBase, 0 };

	for (ModuleEntry& module : modules())
	{
		if (module.base == mainBase)
			attachResult.mainModule = std::move(module);
	}

	return Status::Ok;
}

void Backend::detach()
{
	if (processHandle)
		CloseHandle(processHandle);

	processHandle = nullptr;
	attachedProcessId = 0;
	directoryBase = 0;
}

bool Backend::isAttached() const
{
	return attachedProcessId != 0;
}

std::vector<ModuleEntry> Backend::modules() const
{
	std::vector<ModuleEntry> modules;

	const std::uint64_t processEnvironment = findProcessEnvironment(processHandle);
	const std::uint64_t loaderData = readValue<std::uint64_t>(directoryBase, processEnvironment + LoaderDataOffset).value_or(0);
	if (!loaderData)
		return modules;

	const std::uint64_t listHead = loaderData + LoadOrderListOffset;
	std::uint64_t entryAddress = readValue<std::uint64_t>(directoryBase, listHead).value_or(0);

	while (entryAddress && entryAddress != listHead && modules.size() < MaxModules)
	{
		const auto entry = readValue<LoaderEntry>(directoryBase, entryAddress);
		if (!entry)
			break;

		const auto imageSize = static_cast<std::uint32_t>(entry->imageSize);

		modules.push_back({ readText(directoryBase, entry->name), readText(directoryBase, entry->path), entry->base, imageSize });
		entryAddress = entry->nextEntry;
	}

	return modules;
}

std::vector<RegionEntry> Backend::regions() const
{
	return memoryRegions(processHandle);
}

void Backend::readBatch(std::span<ReadRequest> requests) const
{
	for (ReadRequest& request : requests)
		request.ok = readMemory(directoryBase, request.address, request.destination);
}

bool Backend::write(std::uint64_t, std::span<const std::uint8_t>) const
{
	return false;
}
