#if defined(__linux__)

#include "MemoryPlatform.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#include <elf.h>
#include <fcntl.h>
#include <sys/uio.h>
#include <unistd.h>

namespace
{
	constexpr uint64_t pageSize = 0x1000;
	constexpr size_t commLength = 15;

	struct Mapping
	{
		uint64_t start = 0;
		uint64_t fileOffset = 0;
		std::string path;
	};

	std::string ToLower(std::string text)
	{
		std::ranges::transform(text, text.begin(), [](const unsigned char character)
		                       { return static_cast<char>(std::tolower(character)); });

		return text;
	}

	std::string BaseName(const std::string& path)
	{
		const size_t separator = path.find_last_of("/\\");

		return separator == std::string::npos ? path : path.substr(separator + 1);
	}

	std::filesystem::path ProcPath(const uint32_t processId, const char* entry)
	{
		return std::filesystem::path("/proc") / std::to_string(processId) / entry;
	}

	uint64_t ReadResidentPages(const uint32_t processId)
	{
		std::ifstream file(ProcPath(processId, "statm"));

		uint64_t totalPages = 0;
		uint64_t residentPages = 0;
		file >> totalPages >> residentPages;

		return residentPages;
	}

	std::string ReadArgumentZero(const uint32_t processId)
	{
		std::ifstream file(ProcPath(processId, "cmdline"), std::ios::binary);

		std::string argument;
		std::getline(file, argument, '\0');

		return argument;
	}

	std::string ReadComm(const uint32_t processId)
	{
		std::ifstream file(ProcPath(processId, "comm"));

		std::string comm;
		std::getline(file, comm);

		return comm;
	}

	std::string ReadExecutablePath(const uint32_t processId)
	{
		std::error_code error;
		const auto path = std::filesystem::read_symlink(ProcPath(processId, "exe"), error);

		return error ? std::string() : path.string();
	}

	std::string ReadProcessName(const uint32_t processId)
	{
		const auto lowerComm = ToLower(ReadComm(processId));

		const auto executableName = BaseName(ReadExecutablePath(processId));
		if (!executableName.empty() && ToLower(executableName).starts_with(lowerComm))
			return executableName;

		const auto argumentName = BaseName(ReadArgumentZero(processId));
		if (!argumentName.empty() && ToLower(argumentName).starts_with(lowerComm))
			return argumentName;

		if (ToLower(argumentName).ends_with(".exe"))
			return argumentName;

		return ReadComm(processId);
	}

	bool NameMatches(const std::string& candidate, const std::string& wantedLower)
	{
		if (candidate.empty())
			return false;

		const auto candidateLower = ToLower(candidate);

		return candidateLower == wantedLower || candidateLower == wantedLower + ".exe" || candidateLower + ".exe" == wantedLower;
	}

	bool ProcessMatches(const uint32_t processId, const std::string& wantedLower)
	{
		if (NameMatches(BaseName(ReadArgumentZero(processId)), wantedLower))
			return true;

		if (NameMatches(BaseName(ReadExecutablePath(processId)), wantedLower))
			return true;

		const auto comm = ToLower(ReadComm(processId));

		return comm.size() >= commLength && wantedLower.starts_with(comm);
	}

	std::vector<Mapping> ReadMappings(const uint32_t processId)
	{
		std::ifstream maps(ProcPath(processId, "maps"));
		std::vector<Mapping> mappings;

		std::string line;

		while (std::getline(maps, line))
		{
			std::istringstream stream(line);

			std::string range;
			std::string permissions;
			std::string fileOffset;
			std::string device;
			std::string inode;
			stream >> range >> permissions >> fileOffset >> device >> inode;

			std::string path;
			std::getline(stream >> std::ws, path);

			if (path.empty() || path.front() == '[')
				continue;

			mappings.push_back({
			    std::stoull(range.substr(0, range.find('-')), nullptr, 16),
			    std::stoull(fileOffset, nullptr, 16),
			    path,
			});
		}

		return mappings;
	}

	bool ReadChunk(const uint32_t processId, const uint64_t address, void* buffer, const size_t size)
	{
		iovec local{ buffer, size };
		iovec remote{ reinterpret_cast<void*>(address), size };

		return process_vm_readv(static_cast<pid_t>(processId), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(size);
	}

	bool HasImageHeader(const uint32_t processId, const uint64_t address)
	{
		uint32_t signature = 0;

		if (!ReadChunk(processId, address, &signature, sizeof(signature)))
			return false;

		return (signature & 0xFFFF) == 0x5A4D || signature == 0x464C457F;
	}

	uint64_t ReadElfImageSize(const uint32_t processId, const uint64_t address)
	{
		Elf64_Ehdr header{};

		if (!ReadChunk(processId, address, &header, sizeof(header)) || std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 || header.e_ident[EI_CLASS] != ELFCLASS64)
			return 0;

		uint64_t imageSize = 0;

		for (uint16_t index = 0; index < header.e_phnum; index++)
		{
			Elf64_Phdr segment{};

			if (!ReadChunk(processId, address + header.e_phoff + index * sizeof(segment), &segment, sizeof(segment)))
				return 0;

			if (segment.p_type == PT_LOAD)
				imageSize = std::max<uint64_t>(imageSize, segment.p_vaddr + segment.p_memsz);
		}

		return imageSize;
	}

	bool IsWineExecutableImage(const uint32_t processId, const Mapping& mapping)
	{
		constexpr uint32_t peSignature = 0x4550;
		constexpr uint16_t dllCharacteristic = 0x2000;
		constexpr uint16_t pe32PlusMagic = 0x20B;

		if (!mapping.path.starts_with("/memfd:") || mapping.fileOffset != 0)
			return false;

		uint16_t dosSignature = 0;
		uint32_t peOffset = 0;

		if (!ReadChunk(processId, mapping.start, &dosSignature, sizeof(dosSignature)) || dosSignature != 0x5A4D)
			return false;

		if (!ReadChunk(processId, mapping.start + 0x3C, &peOffset, sizeof(peOffset)))
			return false;

		const uint64_t peHeader = mapping.start + peOffset;

		uint32_t signature = 0;
		uint16_t characteristics = 0;
		uint16_t optionalMagic = 0;
		uint64_t imageBase = 0;

		const bool headerRead = ReadChunk(processId, peHeader, &signature, sizeof(signature)) && ReadChunk(processId, peHeader + 22, &characteristics, sizeof(characteristics)) && ReadChunk(processId, peHeader + 24, &optionalMagic, sizeof(optionalMagic)) && ReadChunk(processId, peHeader + 48, &imageBase, sizeof(imageBase));

		if (!headerRead || signature != peSignature || optionalMagic != pe32PlusMagic)
			return false;

		return !(characteristics & dllCharacteristic) && imageBase == mapping.start;
	}

	bool IsFileView(const uint32_t processId, const std::vector<Mapping>& mappings, const Mapping& view)
	{
		const uint64_t imageEnd = view.start + ReadElfImageSize(processId, view.start);

		return imageEnd != view.start && std::ranges::none_of(mappings, [&](const Mapping& mapping) { return mapping.path == view.path && mapping.start > view.start && mapping.start < imageEnd; });
	}

	uint64_t FindMainModuleBase(const uint32_t processId, const std::vector<Mapping>& mappings, const std::string& processName)
	{
		const auto wantedLower = ToLower(processName);
		const auto executablePath = ReadExecutablePath(processId);

		const auto lowestImage = [&](const auto& matches)
		{
			uint64_t lowest = 0;
			uint64_t lowestFileView = 0;

			for (const auto& mapping : mappings)
			{
				if (mapping.fileOffset != 0 || !matches(mapping) || !HasImageHeader(processId, mapping.start))
					continue;

				auto& candidate = IsFileView(processId, mappings, mapping) ? lowestFileView : lowest;

				if (!candidate || mapping.start < candidate)
					candidate = mapping.start;
			}

			return lowest ? lowest : lowestFileView;
		};

		const uint64_t wineImage = lowestImage([&](const Mapping& mapping)
		                                       { return IsWineExecutableImage(processId, mapping); });

		if (wineImage)
			return wineImage;

		const uint64_t namedImage = lowestImage([&](const Mapping& mapping)
		                                        { return NameMatches(BaseName(mapping.path), wantedLower); });

		if (namedImage)
			return namedImage;

		return lowestImage([&](const Mapping& mapping)
		                   { return mapping.path == executablePath; });
	}
}

uint32_t MemoryPlatform::FindProcess(const std::string_view processName)
{
	const auto wantedLower = ToLower(std::string(processName));
	const auto ownProcessId = static_cast<uint32_t>(getpid());

	uint32_t foundProcessId = 0;
	uint64_t foundResidentPages = 0;

	std::error_code error;

	for (const auto& entry : std::filesystem::directory_iterator("/proc", error))
	{
		const auto directoryName = entry.path().filename().string();
		const char* nameEnd = directoryName.data() + directoryName.size();

		uint32_t processId = 0;
		const auto [end, parseError] = std::from_chars(directoryName.data(), nameEnd, processId);

		if (parseError != std::errc() || end != nameEnd || processId == ownProcessId)
			continue;

		if (!ProcessMatches(processId, wantedLower))
			continue;

		const uint64_t residentPages = ReadResidentPages(processId);

		if (!foundProcessId || residentPages > foundResidentPages)
		{
			foundProcessId = processId;
			foundResidentPages = residentPages;
		}
	}

	return foundProcessId;
}

std::expected<MemoryPlatform::Target, Memory::AttachError> MemoryPlatform::Open(const uint32_t processId)
{
	if (!processId || !std::filesystem::exists(ProcPath(processId, "maps")))
		return std::unexpected(Memory::AttachError::NotFound);

	const auto mappings = ReadMappings(processId);
	if (mappings.empty())
		return std::unexpected(Memory::AttachError::AccessDenied);

	uint8_t probe = 0;
	errno = 0;

	if (!ReadChunk(processId, mappings.front().start, &probe, sizeof(probe)) && (errno == EPERM || errno == EACCES))
		return std::unexpected(Memory::AttachError::AccessDenied);

	Target target;
	target.processId = processId;
	target.processName = ReadProcessName(processId);
	target.baseAddress = FindMainModuleBase(processId, mappings, target.processName);

	if (!target.baseAddress)
		return std::unexpected(Memory::AttachError::NoMainModule);

	target.handle = open(ProcPath(processId, "mem").c_str(), O_RDWR | O_CLOEXEC);

	return target;
}

uint64_t MemoryPlatform::FindModuleBase(const Target& target, const std::string_view moduleName)
{
	const auto wantedLower = ToLower(std::string(moduleName));

	auto mappings = ReadMappings(target.processId);
	std::erase_if(mappings, [&wantedLower](const Mapping& mapping) { return ToLower(BaseName(mapping.path)) != wantedLower; });

	if (mappings.empty())
		return 0;

	std::ranges::sort(mappings, {}, &Mapping::start);

	if (std::ranges::count(mappings, uint64_t{ 0 }, &Mapping::fileOffset) < 2)
		return mappings.front().start;

	for (size_t index = 0; index + 1 < mappings.size(); index++)
	{
		const auto& mapping = mappings[index];
		const uint64_t imageSize = mapping.fileOffset == 0 ? ReadElfImageSize(target.processId, mapping.start) : 0;

		if (mappings[index + 1].start < mapping.start + imageSize)
			return mapping.start;
	}

	return mappings.front().start;
}

void MemoryPlatform::Close(Target& target)
{
	if (target.handle >= 0)
		::close(static_cast<int>(target.handle));

	target.handle = -1;
}

bool MemoryPlatform::Read(const Target& target, const uint64_t address, void* buffer, const size_t size)
{
	if (ReadChunk(target.processId, address, buffer, size))
		return true;

	auto* bytes = static_cast<uint8_t*>(buffer);
	bool complete = true;

	for (size_t done = 0; done < size;)
	{
		const uint64_t current = address + done;
		const size_t chunk = std::min<size_t>(size - done, pageSize - (current & (pageSize - 1)));

		if (!ReadChunk(target.processId, current, bytes + done, chunk))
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
	iovec local{ const_cast<void*>(buffer), size };
	iovec remote{ reinterpret_cast<void*>(address), size };

	if (process_vm_writev(static_cast<pid_t>(target.processId), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(size))
		return true;

	if (target.handle < 0)
		return false;

	return pwrite(static_cast<int>(target.handle), buffer, size, static_cast<off_t>(address)) == static_cast<ssize_t>(size);
}

#endif
