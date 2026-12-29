#include "Protocol.hpp"

#include <algorithm>
#include <cstring>

RequestReader::RequestReader(std::span<const std::uint8_t> body) : remaining(body)
{
}

bool RequestReader::readU32(std::uint32_t& value)
{
	if (remaining.size() < 4)
		return false;

	value = 0;
	for (int index = 0; index < 4; index++)
		value |= static_cast<std::uint32_t>(remaining[index]) << (index * 8);

	remaining = remaining.subspan(4);
	return true;
}

bool RequestReader::readU64(std::uint64_t& value)
{
	if (remaining.size() < 8)
		return false;

	value = 0;
	for (int index = 0; index < 8; index++)
		value |= static_cast<std::uint64_t>(remaining[index]) << (index * 8);

	remaining = remaining.subspan(8);
	return true;
}

bool RequestReader::readBytes(std::size_t count, std::span<const std::uint8_t>& bytes)
{
	if (remaining.size() < count)
		return false;

	bytes = remaining.first(count);
	remaining = remaining.subspan(count);
	return true;
}

bool RequestReader::finished() const
{
	return remaining.empty();
}

void ResponseWriter::writeU8(std::uint8_t value)
{
	bytes.push_back(value);
}

void ResponseWriter::writeU32(std::uint32_t value)
{
	for (int index = 0; index < 4; index++)
		bytes.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
}

void ResponseWriter::writeU64(std::uint64_t value)
{
	for (int index = 0; index < 8; index++)
		bytes.push_back(static_cast<std::uint8_t>(value >> (index * 8)));
}

void ResponseWriter::writeString(const std::string& text)
{
	const std::size_t length = std::min<std::size_t>(text.size(), 0xFFFF);
	bytes.push_back(static_cast<std::uint8_t>(length));
	bytes.push_back(static_cast<std::uint8_t>(length >> 8));
	bytes.insert(bytes.end(), text.begin(), text.begin() + static_cast<std::ptrdiff_t>(length));
}

static std::vector<std::uint8_t> statusOnly(Status status)
{
	return { static_cast<std::uint8_t>(status) };
}

static void writeModule(ResponseWriter& writer, const ModuleEntry& module)
{
	writer.writeString(module.name);
	writer.writeString(module.path);
	writer.writeU64(module.base);
	writer.writeU64(module.size);
}

static std::vector<std::uint8_t> handleHello(RequestReader& reader)
{
	std::uint32_t clientVersion = 0;
	if (!reader.readU32(clientVersion) || !reader.finished())
		return statusOnly(Status::Failed);

	ResponseWriter writer;
	writer.writeU8(static_cast<std::uint8_t>(Status::Ok));
	writer.writeU32(ProtocolVersion);
	writer.writeU32(CapabilityModules | CapabilityRegions | (Backend::canWrite() ? CapabilityWrite : 0));
	return writer.bytes;
}

static std::vector<std::uint8_t> handleListProcesses(RequestReader& reader)
{
	if (!reader.finished())
		return statusOnly(Status::Failed);

	const std::vector<ProcessEntry> processes = Backend::listProcesses();

	ResponseWriter writer;
	writer.writeU8(static_cast<std::uint8_t>(Status::Ok));
	writer.writeU32(static_cast<std::uint32_t>(processes.size()));
	for (const ProcessEntry& process : processes)
	{
		writer.writeU32(process.processId);
		writer.writeU32(process.threadCount);
		writer.writeString(process.name);
	}
	return writer.bytes;
}

static std::vector<std::uint8_t> handleAttach(Backend& backend, RequestReader& reader)
{
	std::uint32_t processId = 0;
	if (!reader.readU32(processId) || !reader.finished())
		return statusOnly(Status::Failed);

	AttachResult attachResult;
	const Status status = backend.attach(processId, attachResult);
	if (status != Status::Ok)
		return statusOnly(status);

	ResponseWriter writer;
	writer.writeU8(static_cast<std::uint8_t>(Status::Ok));
	writer.writeString(attachResult.processName);
	writeModule(writer, attachResult.mainModule);
	return writer.bytes;
}

static std::vector<std::uint8_t> handleModules(const Backend& backend, RequestReader& reader)
{
	if (!reader.finished())
		return statusOnly(Status::Failed);
	if (!backend.isAttached())
		return statusOnly(Status::NotFound);

	const std::vector<ModuleEntry> modules = backend.modules();

	ResponseWriter writer;
	writer.writeU8(static_cast<std::uint8_t>(Status::Ok));
	writer.writeU32(static_cast<std::uint32_t>(modules.size()));
	for (const ModuleEntry& module : modules)
		writeModule(writer, module);
	return writer.bytes;
}

static std::vector<std::uint8_t> handleRegions(const Backend& backend, RequestReader& reader)
{
	if (!reader.finished())
		return statusOnly(Status::Failed);
	if (!backend.isAttached())
		return statusOnly(Status::NotFound);

	const std::vector<RegionEntry> regions = backend.regions();
	if (regions.empty())
		return statusOnly(Status::Failed);

	ResponseWriter writer;
	writer.writeU8(static_cast<std::uint8_t>(Status::Ok));
	writer.writeU32(static_cast<std::uint32_t>(regions.size()));
	for (const RegionEntry& region : regions)
	{
		writer.writeU64(region.base);
		writer.writeU64(region.size);
		writer.writeString(region.protection);
		writer.writeString(region.path);
	}
	return writer.bytes;
}

static std::vector<std::uint8_t> handleRead(const Backend& backend, RequestReader& reader)
{
	struct ReadEntry
	{
		std::uint64_t address = 0;
		std::uint32_t size = 0;
	};

	std::uint32_t entryCount = 0;
	if (!reader.readU32(entryCount))
		return statusOnly(Status::Failed);

	std::vector<ReadEntry> entries;
	std::size_t responseSize = 1;

	for (std::uint32_t index = 0; index < entryCount; index++)
	{
		ReadEntry entry;
		if (!reader.readU64(entry.address) || !reader.readU32(entry.size) || entry.size > MaxReadEntrySize)
			return statusOnly(Status::Failed);
		entries.push_back(entry);

		responseSize += 1 + static_cast<std::size_t>(entry.size);
		if (responseSize > MaxResponseSize)
			return statusOnly(Status::Failed);
	}
	if (!reader.finished())
		return statusOnly(Status::Failed);
	if (!backend.isAttached())
		return statusOnly(Status::NotFound);

	std::vector<std::uint8_t> response(responseSize);
	response[0] = static_cast<std::uint8_t>(Status::Ok);

	std::vector<ReadRequest> requests;
	requests.reserve(entries.size());

	std::uint8_t* destination = response.data() + 1;
	for (const ReadEntry& entry : entries)
	{
		requests.push_back({ entry.address, { destination + 1, entry.size } });
		destination += 1 + static_cast<std::size_t>(entry.size);
	}

	backend.readBatch(requests);

	std::uint8_t* end = response.data() + 1;
	for (const ReadRequest& request : requests)
	{
		*end++ = request.ok ? 1 : 0;
		if (!request.ok)
			continue;

		std::memmove(end, request.destination.data(), request.destination.size());
		end += request.destination.size();
	}

	response.resize(static_cast<std::size_t>(end - response.data()));
	return response;
}

static std::vector<std::uint8_t> handleWrite(const Backend& backend, RequestReader& reader)
{
	std::uint64_t address = 0;
	std::uint32_t size = 0;
	std::span<const std::uint8_t> source;
	if (!reader.readU64(address) || !reader.readU32(size) || !reader.readBytes(size, source) || !reader.finished())
		return statusOnly(Status::Failed);
	if (!backend.isAttached())
		return statusOnly(Status::NotFound);

	return statusOnly(backend.write(address, source) ? Status::Ok : Status::Failed);
}

std::vector<std::uint8_t> handleRequest(Backend& backend, std::span<const std::uint8_t> request)
{
	if (request.empty())
		return statusOnly(Status::Failed);

	RequestReader reader(request.subspan(1));

	switch (static_cast<Opcode>(request[0]))
	{
	case Opcode::Hello:
		return handleHello(reader);
	case Opcode::ListProcesses:
		return handleListProcesses(reader);
	case Opcode::Attach:
		return handleAttach(backend, reader);
	case Opcode::Modules:
		return handleModules(backend, reader);
	case Opcode::Regions:
		return handleRegions(backend, reader);
	case Opcode::Read:
		return handleRead(backend, reader);
	case Opcode::Write:
		return handleWrite(backend, reader);
	}

	return statusOnly(Status::NotSupported);
}
