#include "Backend.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>

#include <windows.h>

// vmmdll.h needs NTSTATUS from here
#include <winternl.h>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4200)
#endif
#include <vmmdll.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

// UEDumper caches pages itself. Paging stays enabled, because names and objects are often in compressed memory.
constexpr DWORD ReadFlags = VMMDLL_FLAG_NOCACHE;
// Scatter reads below a page skip compressed and paged out memory, so always read whole pages.
constexpr DWORD ScatterFlags = ReadFlags | VMMDLL_FLAG_SCATTER_FORCE_PAGEREAD;
constexpr std::uint64_t PageMask = 0xFFF;
constexpr std::uint64_t PebImageBaseOffset = 0x10;

static VMM_HANDLE vmm = nullptr;
static bool writeAllowed = false;

struct VmmDeleter
{
	void operator()(void* memory) const { VMMDLL_MemFree(memory); }
};

template <typename T>
using VmmPointer = std::unique_ptr<T, VmmDeleter>;

static BOOL WINAPI closeOnExit(DWORD)
{
	VMMDLL_CloseAll();
	return FALSE;
}

static std::string toText(const char* text)
{
	return text ? text : "";
}

static bool sameName(const std::string& left, const std::string& right)
{
	return _stricmp(left.c_str(), right.c_str()) == 0;
}

static std::string processName(const VMMDLL_PROCESS_INFORMATION& information)
{
	return information.szNameLong[0] ? information.szNameLong : information.szName;
}

static bool isRunning(const VMMDLL_PROCESS_INFORMATION& information)
{
	return information.dwState == 0;
}

static std::vector<ModuleEntry> readModules(std::uint32_t processId)
{
	PVMMDLL_MAP_MODULE rawMap = nullptr;
	if (!VMMDLL_Map_GetModuleU(vmm, processId, &rawMap, VMMDLL_MODULE_FLAG_NORMAL))
		return {};

	const VmmPointer<VMMDLL_MAP_MODULE> map(rawMap);
	if (map->dwVersion != VMMDLL_MAP_MODULE_VERSION)
		return {};

	std::vector<ModuleEntry> modules;
	for (DWORD index = 0; index < map->cMap; index++)
	{
		const VMMDLL_MAP_MODULEENTRY& module = map->pMap[index];
		if (module.tp != VMMDLL_MODULE_TP_DATA)
			modules.push_back({ toText(module.uszText), toText(module.uszFullName), module.vaBase, module.cbImageSize });
	}
	return modules;
}

static std::string sectionProtection(DWORD characteristics)
{
	std::string protection = "---";
	if (characteristics & IMAGE_SCN_MEM_READ)
		protection[0] = 'r';
	if (characteristics & IMAGE_SCN_MEM_WRITE)
		protection[1] = 'w';
	if (characteristics & IMAGE_SCN_MEM_EXECUTE)
		protection[2] = 'x';
	return protection;
}

// The kernel's MM_* protection: the low 3 bits are the access, the next 2 mark guard, no-access or uncached pages.
static std::string vadProtection(DWORD protection)
{
	static constexpr const char* AccessText[8] = { "---", "r--", "--x", "r-x", "rw-", "rw-", "rwx", "rwx" };
	const bool guardPage = (protection >> 3) == 2;
	return guardPage ? "---" : AccessText[protection & 7];
}

// A VAD has one protection for a whole image, which would hide .rdata and .data from UEDumper, so images use their sections.
static void addImageRegions(std::uint32_t processId, const ModuleEntry& module, std::vector<RegionEntry>& regions)
{
	// The second call only succeeds with exactly the count the first one returned.
	DWORD sectionCount = 0;
	std::vector<IMAGE_SECTION_HEADER> sections;
	if (VMMDLL_ProcessGetSectionsU(vmm, processId, module.name.c_str(), nullptr, 0, &sectionCount) && sectionCount != 0)
	{
		sections.resize(sectionCount);
		if (!VMMDLL_ProcessGetSectionsU(vmm, processId, module.name.c_str(), sections.data(), sectionCount, &sectionCount))
			sections.clear();
	}

	if (sections.empty())
	{
		regions.push_back({ module.base, module.size, "rw-", module.path }); // what UEDumper assumes without regions
		return;
	}

	for (const IMAGE_SECTION_HEADER& section : sections)
	{
		const std::uint64_t start = section.VirtualAddress;
		const std::uint64_t end = std::min((start + section.Misc.VirtualSize + PageMask) & ~PageMask, module.size);
		if (start < end)
			regions.push_back({ module.base + start, end - start, sectionProtection(section.Characteristics), module.path });
	}
}

static bool isImageRegion(const VMMDLL_MAP_VADENTRY& entry)
{
	return entry.fImage;
}

static bool isOnlyReserved(const VMMDLL_MAP_VADENTRY& entry)
{
	return entry.fPrivateMemory && !entry.MemCommit && entry.CommitCharge == 0;
}

static void printExamples()
{
	std::puts("MemProcFS options go after the --\n\n"
	          "  UEDumper-DMA-Provider.exe 7878 -- -device fpga -memmap auto\n"
	          "    The default, also used without any options. Detects which memory the game PC\n"
	          "    really has and only reads that, other reads can make the card stop working.\n\n"
	          "  UEDumper-DMA-Provider.exe 7878 -- -device fpga\n"
	          "    Skips that detection. Use it if the default does not start or finds no processes.\n\n"
	          "  UEDumper-DMA-Provider.exe 7878 -- -device fpga://algo=1 -memmap auto\n"
	          "    Reads in smaller pieces. Slower, use it if many reads are unreadable.\n\n"
	          "  UEDumper-DMA-Provider.exe 7878 -- -device fpga -memmap auto -printf -v\n"
	          "    Prints what MemProcFS does. Use it to see why the card does not open.\n");
}

bool Backend::initialize(std::span<char* const> options)
{
	std::vector<LPCSTR> arguments = { "" };
	for (const char* option : options)
	{
		if (std::string_view(option) == "--allow-write")
			writeAllowed = true;
		else
			arguments.push_back(option);
	}

	const bool useDefault = arguments.size() == 1;
	if (useDefault)
		arguments.insert(arguments.end(), { "-device", "fpga", "-memmap", "auto" });

	std::printf("%s", useDefault ? "No options given, using the default:" : "Using your options:");
	for (const char* argument : std::span(arguments).subspan(1))
		std::printf(" %s", argument);
	std::printf("\nStarting MemProcFS, this can take a while\n");
	std::fflush(stdout);

	// Compressed memory is only readable once the initialization is complete.
	arguments.push_back("-waitinitialize");

	vmm = VMMDLL_Initialize(static_cast<DWORD>(arguments.size()), arguments.data());
	if (!vmm)
	{
		std::fprintf(stderr, "MemProcFS could not start. Close other programs that use the card, then try these\n\n");
		std::fflush(stderr);
		printExamples();
		return false;
	}

	SetConsoleCtrlHandler(closeOnExit, TRUE);
	return true;
}

bool Backend::canWrite()
{
	return writeAllowed;
}

Backend::~Backend()
{
	detach();
}

std::vector<ProcessEntry> Backend::listProcesses()
{
	PVMMDLL_PROCESS_INFORMATION rawInformation = nullptr;
	DWORD count = 0;
	if (!VMMDLL_ProcessGetInformationAll(vmm, &rawInformation, &count))
		return {};

	const VmmPointer<VMMDLL_PROCESS_INFORMATION> information(rawInformation);

	// Counting the threads of every process takes too many reads over DMA, so the count stays 0.
	std::vector<ProcessEntry> processes;
	for (const VMMDLL_PROCESS_INFORMATION& process : std::span(information.get(), count))
	{
		if (isRunning(process))
			processes.push_back({ process.dwPID, 0, processName(process) });
	}
	return processes;
}

Status Backend::attach(std::uint32_t processId, AttachResult& attachResult)
{
	detach();

	VMMDLL_PROCESS_INFORMATION information = {};
	information.magic = VMMDLL_PROCESS_INFORMATION_MAGIC;
	information.wVersion = VMMDLL_PROCESS_INFORMATION_VERSION;
	SIZE_T informationSize = sizeof(information);
	if (processId == 0 || !VMMDLL_ProcessGetInformation(vmm, processId, &information, &informationSize) || !isRunning(information))
		return Status::NotFound;

	attachResult.processName = processName(information);

	std::uint64_t imageBase = 0;
	DWORD bytesRead = 0;
	if (!information.win.vaPEB || !VMMDLL_MemReadEx(vmm, processId, information.win.vaPEB + PebImageBaseOffset, reinterpret_cast<PBYTE>(&imageBase), sizeof(imageBase), &bytesRead, ReadFlags) || bytesRead != sizeof(imageBase))
		imageBase = 0;

	const std::vector<ModuleEntry> modules = readModules(processId);
	const auto mainModule = std::find_if(modules.begin(), modules.end(), [&](const ModuleEntry& module)
	                                     { return imageBase ? module.base == imageBase : sameName(module.name, attachResult.processName); });

	if (mainModule != modules.end())
		attachResult.mainModule = *mainModule;
	else if (imageBase)
		attachResult.mainModule = { attachResult.processName, "", imageBase, 0 }; // UEDumper reads the size from the header
	else
		return Status::NoMainModule;

	attachedProcessId = processId;
	return Status::Ok;
}

void Backend::detach()
{
	attachedProcessId = 0;
}

bool Backend::isAttached() const
{
	return attachedProcessId != 0;
}

std::vector<ModuleEntry> Backend::modules() const
{
	return readModules(attachedProcessId);
}

std::vector<RegionEntry> Backend::regions() const
{
	std::vector<RegionEntry> regions;
	for (const ModuleEntry& module : readModules(attachedProcessId))
		addImageRegions(attachedProcessId, module, regions);

	PVMMDLL_MAP_VAD rawMap = nullptr;
	if (VMMDLL_Map_GetVadU(vmm, attachedProcessId, TRUE, &rawMap))
	{
		const VmmPointer<VMMDLL_MAP_VAD> map(rawMap);
		const DWORD entryCount = map->dwVersion == VMMDLL_MAP_VAD_VERSION ? map->cMap : 0;
		for (DWORD index = 0; index < entryCount; index++)
		{
			const VMMDLL_MAP_VADENTRY& entry = map->pMap[index];
			if (!isImageRegion(entry) && !isOnlyReserved(entry))
				regions.push_back({ entry.vaStart, entry.vaEnd + 1 - entry.vaStart, vadProtection(entry.Protection), entry.fFile ? toText(entry.uszText) : "" });
		}
	}

	std::sort(regions.begin(), regions.end(), [](const RegionEntry& left, const RegionEntry& right)
	          { return left.base < right.base; });
	return regions;
}

void Backend::readBatch(std::span<ReadRequest> requests) const
{
	const VMMDLL_SCATTER_HANDLE scatter = VMMDLL_Scatter_Initialize(vmm, attachedProcessId, ScatterFlags);
	if (!scatter)
		return;

	std::vector<DWORD> bytesRead(requests.size());
	std::vector<bool> prepared(requests.size());
	for (std::size_t index = 0; index < requests.size(); index++)
	{
		const std::span<std::uint8_t> destination = requests[index].destination;
		if (!destination.empty())
			prepared[index] = VMMDLL_Scatter_PrepareEx(scatter, requests[index].address, static_cast<DWORD>(destination.size()), destination.data(), &bytesRead[index]);
	}

	VMMDLL_Scatter_ExecuteRead(scatter);
	VMMDLL_Scatter_CloseHandle(scatter);

	for (std::size_t index = 0; index < requests.size(); index++)
	{
		const std::size_t size = requests[index].destination.size();
		requests[index].ok = size == 0 || (prepared[index] && bytesRead[index] == size);
	}
}

bool Backend::write(std::uint64_t address, std::span<const std::uint8_t> source) const
{
	if (!writeAllowed)
		return false;

	return source.empty() || VMMDLL_MemWrite(vmm, attachedProcessId, address, const_cast<PBYTE>(source.data()), static_cast<DWORD>(source.size()));
}
