#include "MDK/Memory.hpp"

#include "MemoryPlatform.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <utility>
#include <vector>

namespace
{
	MemoryPlatform::Target target;
	bool attached = false;
	std::vector<std::pair<std::string, uint64_t>> moduleBases;

	Memory::ReadHandler customRead;
	Memory::WriteHandler customWrite;

	uint64_t readCount = 0;
	uint64_t writeCount = 0;

	bool ParseProcessId(const std::string_view text, uint32_t& processId)
	{
		if (text.empty() || !std::ranges::all_of(text, [](const unsigned char character)
		                                         { return std::isdigit(character); }))
			return false;

		const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), processId);

		return error == std::errc() && end == text.data() + text.size();
	}
}

uint32_t Memory::FindProcess(const std::string_view processName)
{
	return MemoryPlatform::FindProcess(processName);
}

std::expected<void, Memory::AttachError> Memory::Attach(const uint32_t processId)
{
	Detach();

	auto opened = MemoryPlatform::Open(processId);
	if (!opened)
		return std::unexpected(opened.error());

	target = std::move(*opened);
	attached = true;

	return {};
}

std::expected<void, Memory::AttachError> Memory::Attach(const std::string_view processName)
{
	uint32_t processId = 0;

	if (!ParseProcessId(processName, processId))
		processId = FindProcess(processName);

	if (!processId)
		return std::unexpected(AttachError::NotFound);

	return Attach(processId);
}

void Memory::Detach()
{
	if (attached)
		MemoryPlatform::Close(target);

	target = {};
	moduleBases.clear();
	attached = false;
}

const char* Memory::Describe(const AttachError error)
{
	switch (error)
	{
	case AttachError::NotFound: return "the process was not found";
	case AttachError::AccessDenied: return "access was denied (run as administrator or root, or allow ptrace)";
	case AttachError::NoMainModule: return "the main module of the process was not found";
	}

	return "unknown error";
}

void Memory::SetHandlers(ReadHandler readHandler, WriteHandler writeHandler)
{
	customRead = std::move(readHandler);
	customWrite = std::move(writeHandler);
}

bool Memory::IsAttached()
{
	return attached;
}

uint32_t Memory::ProcessId()
{
	return target.processId;
}

const std::string& Memory::ProcessName()
{
	return target.processName;
}

uint64_t Memory::BaseAddress()
{
	return target.baseAddress;
}

uint64_t Memory::ModuleBaseAddress(const std::string_view moduleName)
{
	if (moduleName.empty())
		return target.baseAddress;

	if (!attached)
		return 0;

	for (const auto& [name, baseAddress] : moduleBases)
	{
		if (name == moduleName)
			return baseAddress;
	}

	const uint64_t baseAddress = MemoryPlatform::FindModuleBase(target, moduleName);

	if (baseAddress)
		moduleBases.emplace_back(moduleName, baseAddress);

	return baseAddress;
}

uint64_t Memory::ReadCount()
{
	return readCount;
}

uint64_t Memory::WriteCount()
{
	return writeCount;
}

bool Memory::Read(const uint64_t address, void* buffer, const size_t size)
{
	readCount++;

	if (customRead)
		return customRead(address, buffer, size);

	if (!attached)
	{
		std::memset(buffer, 0, size);
		return false;
	}

	return MemoryPlatform::Read(target, address, buffer, size);
}

bool Memory::Write(const uint64_t address, const void* buffer, const size_t size)
{
	writeCount++;

	if (customWrite)
		return customWrite(address, buffer, size);

	if (!attached)
		return false;

	return MemoryPlatform::Write(target, address, buffer, size);
}
