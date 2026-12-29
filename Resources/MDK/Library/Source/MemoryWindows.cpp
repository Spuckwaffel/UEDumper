#if defined(_WIN32)

#include "MemoryPlatform.hpp"

#include <algorithm>
#include <cctype>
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

	std::string ToLower(std::string text)
	{
		std::ranges::transform(text, text.begin(), [](const unsigned char character)
		                       { return static_cast<char>(std::tolower(character)); });

		return text;
	}

	HANDLE ProcessHandle(const intptr_t handle)
	{
		return reinterpret_cast<HANDLE>(handle);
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

	template <typename Visitor>
	void ForEachProcess(Visitor&& visit)
	{
		const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (snapshot == INVALID_HANDLE_VALUE)
			return;

		PROCESSENTRY32W entry{};
		entry.dwSize = sizeof(entry);

		if (Process32FirstW(snapshot, &entry))
		{
			do
			{
				if (visit(entry))
					break;
			} while (Process32NextW(snapshot, &entry));
		}

		CloseHandle(snapshot);
	}

	bool FindMainModule(const uint32_t processId, std::string& processName, uint64_t& baseAddress)
	{
		const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, processId);
		if (snapshot == INVALID_HANDLE_VALUE)
			return false;

		MODULEENTRY32W entry{};
		entry.dwSize = sizeof(entry);

		const bool found = Module32FirstW(snapshot, &entry);

		if (found)
		{
			processName = ToUtf8(entry.szModule);
			baseAddress = reinterpret_cast<uint64_t>(entry.modBaseAddr);
		}

		CloseHandle(snapshot);
		return found;
	}
}

uint32_t MemoryPlatform::FindProcess(const std::string_view processName)
{
	const auto wantedLower = ToLower(std::string(processName));
	const DWORD ownProcessId = GetCurrentProcessId();

	uint32_t foundProcessId = 0;
	size_t foundWorkingSet = 0;

	ForEachProcess([&](const PROCESSENTRY32W& entry)
	               {
		if (entry.th32ProcessID == 0 || entry.th32ProcessID == ownProcessId)
			return false;

		const auto candidateLower = ToLower(ToUtf8(entry.szExeFile));

		if (candidateLower != wantedLower && candidateLower != wantedLower + ".exe")
			return false;

		const size_t workingSet = ReadWorkingSet(entry.th32ProcessID);

		if (!foundProcessId || workingSet > foundWorkingSet)
		{
			foundProcessId = entry.th32ProcessID;
			foundWorkingSet = workingSet;
		}

		return false; });

	return foundProcessId;
}

std::expected<MemoryPlatform::Target, Memory::AttachError> MemoryPlatform::Open(const uint32_t processId)
{
	if (!processId)
		return std::unexpected(Memory::AttachError::NotFound);

	const HANDLE openedProcess = OpenProcess(processAccess, FALSE, processId);

	if (!openedProcess)
	{
		const bool denied = GetLastError() == ERROR_ACCESS_DENIED;

		return std::unexpected(denied ? Memory::AttachError::AccessDenied : Memory::AttachError::NotFound);
	}

	Target target;
	target.processId = processId;
	target.handle = reinterpret_cast<intptr_t>(openedProcess);

	if (!FindMainModule(processId, target.processName, target.baseAddress))
	{
		Close(target);
		return std::unexpected(Memory::AttachError::NoMainModule);
	}

	return target;
}

uint64_t MemoryPlatform::FindModuleBase(const Target& target, const std::string_view moduleName)
{
	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, target.processId);
	if (snapshot == INVALID_HANDLE_VALUE)
		return 0;

	const auto wantedLower = ToLower(std::string(moduleName));

	MODULEENTRY32W entry{};
	entry.dwSize = sizeof(entry);

	uint64_t baseAddress = 0;

	if (Module32FirstW(snapshot, &entry))
	{
		do
		{
			if (ToLower(ToUtf8(entry.szModule)) == wantedLower)
			{
				baseAddress = reinterpret_cast<uint64_t>(entry.modBaseAddr);
				break;
			}
		} while (Module32NextW(snapshot, &entry));
	}

	CloseHandle(snapshot);
	return baseAddress;
}

void MemoryPlatform::Close(Target& target)
{
	if (target.handle != -1)
		CloseHandle(ProcessHandle(target.handle));

	target.handle = -1;
}

bool MemoryPlatform::Read(const Target& target, const uint64_t address, void* buffer, const size_t size)
{
	const HANDLE process = ProcessHandle(target.handle);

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

bool MemoryPlatform::Write(const Target& target, const uint64_t address, const void* buffer, const size_t size)
{
	SIZE_T bytesWritten = 0;

	return WriteProcessMemory(ProcessHandle(target.handle), reinterpret_cast<LPVOID>(address), buffer, size, &bytesWritten) && bytesWritten == size;
}

#endif
