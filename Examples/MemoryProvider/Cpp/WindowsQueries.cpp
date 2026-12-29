#include "WindowsQueries.hpp"

#include <windows.h>

#include <psapi.h>
#include <tlhelp32.h>

static std::string protectionText(DWORD protection)
{
	switch (protection & 0xFF)
	{
	case PAGE_READONLY:
		return "r--";
	case PAGE_READWRITE:
	case PAGE_WRITECOPY:
		return "rw-";
	case PAGE_EXECUTE:
		return "--x";
	case PAGE_EXECUTE_READ:
		return "r-x";
	case PAGE_EXECUTE_READWRITE:
	case PAGE_EXECUTE_WRITECOPY:
		return "rwx";
	default:
		return "---";
	}
}

std::string toUtf8(const wchar_t* wideText)
{
	const int requiredSize = WideCharToMultiByte(CP_UTF8, 0, wideText, -1, nullptr, 0, nullptr, nullptr);
	if (requiredSize <= 1)
		return {};

	std::string utf8Text(static_cast<std::size_t>(requiredSize - 1), '\0');
	WideCharToMultiByte(CP_UTF8, 0, wideText, -1, utf8Text.data(), requiredSize, nullptr, nullptr);
	return utf8Text;
}

std::vector<ProcessEntry> runningProcesses()
{
	std::vector<ProcessEntry> processes;

	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot == INVALID_HANDLE_VALUE)
		return processes;

	const DWORD ownProcessId = GetCurrentProcessId();
	PROCESSENTRY32W processEntry = {};
	processEntry.dwSize = sizeof(processEntry);

	if (Process32FirstW(snapshot, &processEntry))
	{
		do
		{
			if (processEntry.th32ProcessID == 0 || processEntry.th32ProcessID == ownProcessId)
				continue;

			processes.push_back({ processEntry.th32ProcessID, processEntry.cntThreads, toUtf8(processEntry.szExeFile) });
		} while (Process32NextW(snapshot, &processEntry));
	}

	CloseHandle(snapshot);
	return processes;
}

std::string runningProcessName(std::uint32_t processId)
{
	for (const ProcessEntry& process : runningProcesses())
	{
		if (process.processId == processId)
			return process.name;
	}

	return {};
}

std::vector<RegionEntry> memoryRegions(void* processHandle)
{
	std::vector<RegionEntry> regions;
	MEMORY_BASIC_INFORMATION information = {};
	std::uint64_t address = 0;

	while (VirtualQueryEx(processHandle, reinterpret_cast<LPCVOID>(address), &information, sizeof(information)) == sizeof(information))
	{
		const std::uint64_t regionBase = reinterpret_cast<std::uint64_t>(information.BaseAddress);

		if (information.State == MEM_COMMIT)
		{
			std::string path;
			if (information.Type != MEM_PRIVATE)
			{
				wchar_t mappedPath[MAX_PATH] = {};
				if (K32GetMappedFileNameW(processHandle, information.BaseAddress, mappedPath, MAX_PATH))
					path = toUtf8(mappedPath);
			}

			regions.push_back({ regionBase, information.RegionSize, protectionText(information.Protect), std::move(path) });
		}

		const std::uint64_t nextAddress = regionBase + information.RegionSize;
		if (nextAddress <= address)
			break;

		address = nextAddress;
	}

	return regions;
}
