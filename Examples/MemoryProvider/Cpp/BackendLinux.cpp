#include "Backend.hpp"

#include <cstdio>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <sys/uio.h>
#include <unistd.h>

static std::string procPath(std::uint32_t processId, const char* entry)
{
	return "/proc/" + std::to_string(processId) + "/" + entry;
}

static bool parseProcessId(const char* text, std::uint32_t& processId)
{
	if (*text == '\0')
		return false;

	char* end = nullptr;
	const unsigned long parsed = std::strtoul(text, &end, 10);
	if (*end != '\0' || parsed == 0 || parsed > UINT32_MAX)
		return false;

	processId = static_cast<std::uint32_t>(parsed);
	return true;
}

static std::string fileName(const std::string& path)
{
	const std::size_t slash = path.find_last_of("/\\");
	return slash == std::string::npos ? path : path.substr(slash + 1);
}

static std::string readExecutablePath(std::uint32_t processId)
{
	char linkTarget[PATH_MAX] = {};
	const ssize_t length = readlink(procPath(processId, "exe").c_str(), linkTarget, sizeof(linkTarget) - 1);
	if (length <= 0)
		return {};

	std::string path(linkTarget, static_cast<std::size_t>(length));
	const std::string deletedSuffix = " (deleted)";
	if (path.ends_with(deletedSuffix))
		path.resize(path.size() - deletedSuffix.size());
	return path;
}

static std::string lowercase(std::string text)
{
	for (char& character : text)
		character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
	return text;
}

static std::string processName(std::uint32_t processId)
{
	std::ifstream commFile(procPath(processId, "comm"));
	std::string commName;
	std::getline(commFile, commName);
	const std::string lowerComm = lowercase(commName);

	const std::string executableName = fileName(readExecutablePath(processId));
	if (!executableName.empty() && lowercase(executableName).starts_with(lowerComm))
		return executableName;

	std::ifstream cmdlineFile(procPath(processId, "cmdline"), std::ios::binary);
	std::string argumentZero;
	std::getline(cmdlineFile, argumentZero, '\0');

	const std::string argumentName = fileName(argumentZero);
	if (!argumentName.empty() && lowercase(argumentName).starts_with(lowerComm))
		return argumentName;

	if (lowercase(argumentName).ends_with(".exe"))
		return argumentName;

	return commName;
}

static std::uint32_t threadCount(std::uint32_t processId)
{
	DIR* taskDirectory = opendir(procPath(processId, "task").c_str());
	if (!taskDirectory)
		return 0;

	std::uint32_t count = 0;
	while (const dirent* entry = readdir(taskDirectory))
	{
		std::uint32_t threadId = 0;
		if (parseProcessId(entry->d_name, threadId))
			count++;
	}

	closedir(taskDirectory);
	return count;
}

static std::vector<RegionEntry> readMaps(std::uint32_t processId)
{
	std::vector<RegionEntry> regions;
	std::ifstream mapsFile(procPath(processId, "maps"));
	std::string line;

	while (std::getline(mapsFile, line))
	{
		std::istringstream lineStream(line);
		std::string addressRange;
		std::string permissions;
		std::string offset;
		std::string device;
		std::string inode;
		lineStream >> addressRange >> permissions >> offset >> device >> inode;

		const std::size_t dash = addressRange.find('-');
		if (dash == std::string::npos || permissions.size() < 3)
			continue;

		std::string path;
		std::getline(lineStream >> std::ws, path);

		RegionEntry region;
		region.base = std::strtoull(addressRange.substr(0, dash).c_str(), nullptr, 16);
		region.size = std::strtoull(addressRange.substr(dash + 1).c_str(), nullptr, 16) - region.base;
		region.protection = permissions.substr(0, 3);
		region.path = path;
		regions.push_back(std::move(region));
	}

	return regions;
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

	return true;
}

bool Backend::canWrite()
{
	return true;
}

std::vector<ProcessEntry> Backend::listProcesses()
{
	std::vector<ProcessEntry> processes;
	DIR* procDirectory = opendir("/proc");
	if (!procDirectory)
		return processes;

	const std::uint32_t ownProcessId = static_cast<std::uint32_t>(getpid());
	while (const dirent* entry = readdir(procDirectory))
	{
		ProcessEntry process;
		if (!parseProcessId(entry->d_name, process.processId) || process.processId == ownProcessId)
			continue;

		process.name = processName(process.processId);
		if (process.name.empty())
			continue;

		process.threadCount = threadCount(process.processId);
		processes.push_back(std::move(process));
	}

	closedir(procDirectory);
	return processes;
}

Status Backend::attach(std::uint32_t processId, AttachResult& attachResult)
{
	detach();

	if (access(procPath(processId, "").c_str(), F_OK) != 0)
		return Status::NotFound;

	const int openedMemoryFile = open(procPath(processId, "mem").c_str(), O_RDWR | O_CLOEXEC);
	const int fallbackMemoryFile = openedMemoryFile >= 0 ? openedMemoryFile : open(procPath(processId, "mem").c_str(), O_RDONLY | O_CLOEXEC);
	if (fallbackMemoryFile < 0)
		return errno == ENOENT || errno == ESRCH ? Status::NotFound : Status::AccessDenied;

	attachResult.processName = processName(processId);
	const std::string executablePath = readExecutablePath(processId);

	const std::vector<RegionEntry> regions = readMaps(processId);
	const std::string wantedName = lowercase(attachResult.processName);

	const auto lowestRegion = [&regions](const auto& matches)
	{
		const RegionEntry* lowest = nullptr;

		for (const RegionEntry& region : regions)
		{
			if (matches(region) && (!lowest || region.base < lowest->base))
				lowest = &region;
		}

		return lowest;
	};

	const RegionEntry* mainRegion = lowestRegion([&wantedName](const RegionEntry& region)
	                                             { return !region.path.empty() && lowercase(fileName(region.path)) == wantedName; });

	if (!mainRegion)
	{
		mainRegion = lowestRegion([&executablePath](const RegionEntry& region)
		                          { return !executablePath.empty() && region.path == executablePath; });
	}

	if (!mainRegion)
	{
		close(fallbackMemoryFile);
		return Status::NoMainModule;
	}

	attachResult.mainModule.name = fileName(mainRegion->path);
	attachResult.mainModule.path = mainRegion->path;
	attachResult.mainModule.base = mainRegion->base;
	attachResult.mainModule.size = 0;

	attachedProcessId = processId;
	memoryFile = fallbackMemoryFile;
	return Status::Ok;
}

void Backend::detach()
{
	if (memoryFile >= 0)
		close(memoryFile);

	memoryFile = -1;
	attachedProcessId = 0;
}

bool Backend::isAttached() const
{
	return attachedProcessId != 0;
}

std::vector<ModuleEntry> Backend::modules() const
{
	std::vector<ModuleEntry> modules;

	for (const RegionEntry& region : readMaps(attachedProcessId))
	{
		if (region.path.empty() || region.path.front() != '/')
			continue;

		ModuleEntry* existing = nullptr;
		for (ModuleEntry& module : modules)
		{
			if (module.path == region.path)
				existing = &module;
		}

		if (!existing)
		{
			modules.push_back({ fileName(region.path), region.path, region.base, region.size });
			continue;
		}

		const std::uint64_t moduleEnd = std::max(existing->base + existing->size, region.base + region.size);
		existing->base = std::min(existing->base, region.base);
		existing->size = moduleEnd - existing->base;
	}

	return modules;
}

std::vector<RegionEntry> Backend::regions() const
{
	return readMaps(attachedProcessId);
}

void Backend::readBatch(std::span<ReadRequest> requests) const
{
	for (ReadRequest& request : requests)
	{
		const std::span<std::uint8_t> destination = request.destination;
		const auto size = static_cast<ssize_t>(destination.size());

		iovec localVector = { destination.data(), destination.size() };
		iovec remoteVector = { reinterpret_cast<void*>(request.address), destination.size() };

		request.ok = destination.empty() ||
		             process_vm_readv(static_cast<pid_t>(attachedProcessId), &localVector, 1, &remoteVector, 1, 0) == size ||
		             pread(memoryFile, destination.data(), destination.size(), static_cast<off_t>(request.address)) == size;
	}
}

bool Backend::write(std::uint64_t address, std::span<const std::uint8_t> source) const
{
	if (source.empty())
		return true;

	iovec localVector = { const_cast<std::uint8_t*>(source.data()), source.size() };
	iovec remoteVector = { reinterpret_cast<void*>(address), source.size() };
	if (process_vm_writev(static_cast<pid_t>(attachedProcessId), &localVector, 1, &remoteVector, 1, 0) == static_cast<ssize_t>(source.size()))
		return true;

	return pwrite(memoryFile, source.data(), source.size(), static_cast<off_t>(address)) == static_cast<ssize_t>(source.size());
}
