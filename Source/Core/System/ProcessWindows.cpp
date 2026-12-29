#include "Core/Base/Platform.hpp"

#if UEDUMPER_WINDOWS

#include "Core/Base/TextHelpers.hpp"
#include "Core/System/Process.hpp"

#include <algorithm>
#include <cstring>

#include <windows.h>

#include <psapi.h>
#include <tlhelp32.h>

namespace
{
	constexpr uint64_t pageSize = 0x1000;

	constexpr DWORD processAccess = PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_LIMITED_INFORMATION;

	std::string ToUtf8(const wchar_t* wideText)
	{
		const int size = WideCharToMultiByte(CP_UTF8, 0, wideText, -1, nullptr, 0, nullptr, nullptr);
		if (size <= 1)
			return {};

		std::string text(static_cast<size_t>(size - 1), '\0');
		WideCharToMultiByte(CP_UTF8, 0, wideText, -1, text.data(), size, nullptr, nullptr);

		return text;
	}

	HANDLE ProcessHandle(const intptr_t handle)
	{
		return reinterpret_cast<HANDLE>(handle);
	}

	std::string ProtectionText(const DWORD protection)
	{
		switch (protection & 0xFF)
		{
		case PAGE_READONLY: return "r--";
		case PAGE_READWRITE: return "rw-";
		case PAGE_WRITECOPY: return "rw-";
		case PAGE_EXECUTE: return "--x";
		case PAGE_EXECUTE_READ: return "r-x";
		case PAGE_EXECUTE_READWRITE: return "rwx";
		case PAGE_EXECUTE_WRITECOPY: return "rwx";
		default: return "---";
		}
	}

	bool ReadChunk(const HANDLE process, const uint64_t address, void* buffer, const size_t size)
	{
		SIZE_T bytesRead = 0;

		return ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address), buffer, size, &bytesRead) && bytesRead == size;
	}

	size_t ReadWorkingSet(const DWORD processId)
	{
		const HANDLE openedProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
		if (!openedProcess)
			return 0;

		PROCESS_MEMORY_COUNTERS counters{};
		counters.cb = sizeof(counters);

		const bool measured = K32GetProcessMemoryInfo(openedProcess, &counters, sizeof(counters));
		CloseHandle(openedProcess);

		return measured ? counters.WorkingSetSize : 0;
	}
}

std::vector<RunningProcess> Process::NativeList()
{
	std::vector<RunningProcess> processes;

	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot == INVALID_HANDLE_VALUE)
		return processes;

	const DWORD ownProcessId = GetCurrentProcessId();

	PROCESSENTRY32W entry{};
	entry.dwSize = sizeof(entry);

	if (Process32FirstW(snapshot, &entry))
	{
		do
		{
			if (entry.th32ProcessID == 0 || entry.th32ProcessID == ownProcessId)
				continue;

			DWORD sessionId = 0;
			const bool system = !ProcessIdToSessionId(entry.th32ProcessID, &sessionId) || sessionId == 0;

			processes.push_back({ entry.th32ProcessID, ToUtf8(entry.szExeFile), static_cast<int>(entry.cntThreads), {}, system });
		} while (Process32NextW(snapshot, &entry));
	}

	CloseHandle(snapshot);
	return processes;
}

uint32_t Process::NativeFind(const std::string& processName)
{
	const auto wantedLower = TextHelpers::Lowercase(processName);

	uint32_t foundProcessId = 0;
	size_t foundWorkingSet = 0;

	for (const auto& process : List())
	{
		const auto candidateLower = TextHelpers::Lowercase(process.name);

		if (candidateLower != wantedLower && candidateLower != wantedLower + ".exe")
			continue;

		const size_t workingSet = ReadWorkingSet(process.processId);

		if (!foundProcessId || workingSet > foundWorkingSet)
		{
			foundProcessId = process.processId;
			foundWorkingSet = workingSet;
		}
	}

	return foundProcessId;
}

std::expected<Process, AttachError> Process::NativeAttach(const uint32_t processId)
{
	if (!processId)
		return std::unexpected(AttachError::NotFound);

	const HANDLE openedProcess = OpenProcess(processAccess, FALSE, processId);

	if (!openedProcess)
	{
		const bool denied = GetLastError() == ERROR_ACCESS_DENIED;

		return std::unexpected(denied ? AttachError::AccessDenied : AttachError::NotFound);
	}

	Process process;
	process.processId = processId;
	process.handle = reinterpret_cast<intptr_t>(openedProcess);

	for (const auto& running : List())
	{
		if (running.processId != processId)
			continue;

		process.processName = running.name;
		break;
	}

	const auto modules = process.Modules();
	if (modules.empty())
		return std::unexpected(AttachError::NoMainModule);

	process.mainImage = modules.front();

	return process;
}

void Process::Close()
{
	if (handle != -1)
		CloseHandle(ProcessHandle(handle));

	handle = -1;
}

std::vector<Module> Process::NativeModules() const
{
	std::vector<Module> modules;

	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, processId);
	if (snapshot == INVALID_HANDLE_VALUE)
		return modules;

	MODULEENTRY32W entry{};
	entry.dwSize = sizeof(entry);

	if (Module32FirstW(snapshot, &entry))
	{
		do
		{
			modules.push_back({
				ToUtf8(entry.szModule),
				ToUtf8(entry.szExePath),
				reinterpret_cast<uint64_t>(entry.modBaseAddr),
				entry.modBaseSize,
			});
		} while (Module32NextW(snapshot, &entry));
	}

	CloseHandle(snapshot);
	return modules;
}

std::vector<MemoryRegion> Process::NativeRegions() const
{
	std::vector<MemoryRegion> regions;

	const HANDLE process = ProcessHandle(handle);

	MEMORY_BASIC_INFORMATION information{};
	uint64_t address = 0;

	while (VirtualQueryEx(process, reinterpret_cast<LPCVOID>(address), &information, sizeof(information)) == sizeof(information))
	{
		const auto regionBase = reinterpret_cast<uint64_t>(information.BaseAddress);

		if (information.State == MEM_COMMIT)
		{
			std::string path;

			if (information.Type != MEM_PRIVATE)
			{
				wchar_t mappedPath[MAX_PATH]{};

				if (K32GetMappedFileNameW(process, information.BaseAddress, mappedPath, MAX_PATH))
					path = ToUtf8(mappedPath);
			}

			regions.push_back({ regionBase, information.RegionSize, ProtectionText(information.Protect), std::move(path) });
		}

		const uint64_t nextAddress = regionBase + information.RegionSize;
		if (nextAddress <= address)
			break;

		address = nextAddress;
	}

	return regions;
}

bool Process::NativeRead(const uint64_t address, void* buffer, const size_t size) const
{
	const HANDLE process = ProcessHandle(handle);

	if (ReadChunk(process, address, buffer, size))
		return true;

	auto* bytes = static_cast<uint8_t*>(buffer);
	bool complete = true;

	for (size_t done = 0; done < size;)
	{
		const uint64_t current = address + done;
		const size_t chunk = std::min<size_t>(size - done, pageSize - (current & (pageSize - 1)));

		if (!ReadChunk(process, current, bytes + done, chunk))
		{
			std::memset(bytes + done, 0, chunk);
			complete = false;
		}

		done += chunk;
	}

	return complete;
}

bool Process::NativeWrite(const uint64_t address, const void* buffer, const size_t size) const
{
	SIZE_T bytesWritten = 0;

	return WriteProcessMemory(ProcessHandle(handle), reinterpret_cast<LPVOID>(address), buffer, size, &bytesWritten) && bytesWritten == size;
}

#endif
