#pragma once

#include "MDK/Memory.hpp"

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

namespace MemoryPlatform
{
	struct Target
	{
		uint32_t processId = 0;
		intptr_t handle = -1;
		std::string processName;
		uint64_t baseAddress = 0;
	};

	uint32_t FindProcess(std::string_view processName);

	std::expected<Target, Memory::AttachError> Open(uint32_t processId);

	void Close(Target& target);

	uint64_t FindModuleBase(const Target& target, std::string_view moduleName);

	bool Read(const Target& target, uint64_t address, void* buffer, size_t size);

	bool Write(const Target& target, uint64_t address, const void* buffer, size_t size);
}
