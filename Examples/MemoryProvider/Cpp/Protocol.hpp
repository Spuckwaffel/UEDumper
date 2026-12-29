#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "Backend.hpp"

constexpr std::uint32_t ProtocolVersion = 1;
constexpr std::uint32_t CapabilityModules = 1;
constexpr std::uint32_t CapabilityRegions = 2;
constexpr std::uint32_t CapabilityWrite = 4;
constexpr std::uint32_t MaxReadEntrySize = 16 * 1024 * 1024;
constexpr std::size_t MaxResponseSize = 1024 * 1024 * 1024;

enum class Opcode : std::uint8_t
{
	Hello = 0x01,
	ListProcesses = 0x02,
	Attach = 0x03,
	Modules = 0x04,
	Regions = 0x05,
	Read = 0x06,
	Write = 0x07,
};

class RequestReader
{
public:
	explicit RequestReader(std::span<const std::uint8_t> body);

	bool readU32(std::uint32_t& value);
	bool readU64(std::uint64_t& value);
	bool readBytes(std::size_t count, std::span<const std::uint8_t>& bytes);
	bool finished() const;

private:
	std::span<const std::uint8_t> remaining;
};

class ResponseWriter
{
public:
	void writeU8(std::uint8_t value);
	void writeU32(std::uint32_t value);
	void writeU64(std::uint64_t value);
	void writeString(const std::string& text);

	std::vector<std::uint8_t> bytes;
};

std::vector<std::uint8_t> handleRequest(Backend& backend, std::span<const std::uint8_t> request);
