#include "Core/Live/LiveMemory.hpp"

#include "Core/Base/Logger.hpp"

Live::LiveMemory::LiveMemory(const Process& process) : process(process) {}

Live::LiveMemory::~LiveMemory()
{
	Stop();
}

void Live::LiveMemory::Start()
{
	if (worker.joinable())
		return;

	worker = std::jthread([this](const std::stop_token& stopToken) { Run(stopToken); });
}

void Live::LiveMemory::Stop()
{
	if (!worker.joinable())
		return;

	worker.request_stop();
	sleepCondition.notify_all();
	worker.join();
}

void Live::LiveMemory::Run(const std::stop_token& stopToken)
{
	Logger::Log(LogLevel::Debug, "LIVEMEM", "Started block loop!");

	while (!stopToken.stop_requested())
	{
		Refresh();

		std::unique_lock lock(sleepMutex);
		sleepCondition.wait_for(lock, stopToken, updateInterval, [] { return false; });
	}

	Logger::Log(LogLevel::Debug, "LIVEMEM", "Stopped block loop!");
}

void Live::LiveMemory::Refresh()
{
	std::lock_guard lock(blocksMutex);

	const auto time = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());

	for (auto& [address, block] : memoryBlocks)
	{
		if (block.usageCounter == 0)
			continue;

		block.updateTimeStamp = time;
		process.Read(address, block.buffer.data(), block.buffer.size());
		block.usageCounter = 0;
	}
}

Live::LiveMemory::MemoryBlock* Live::LiveMemory::AddBlock(const uint64_t address, const int size)
{
	std::lock_guard lock(blocksMutex);

	if (size <= 0)
	{
		Logger::Log(LogLevel::Error, "LIVEMEM", "Couldnt add memory block with size %d", size);
		return nullptr;
	}

	if (const auto existing = memoryBlocks.find(address); existing != memoryBlocks.end())
	{
		auto& block = existing->second;
		block.usageCounter++;

		if (static_cast<size_t>(size) > block.buffer.size())
			block.buffer.resize(static_cast<size_t>(size));

		return &block;
	}

	MemoryBlock block;
	block.gameAddress = address;
	block.buffer.resize(static_cast<size_t>(size));
	block.usageCounter++;

	auto& inserted = memoryBlocks.emplace(address, std::move(block)).first->second;

	Logger::Log(LogLevel::Info, "LIVEMEM", "Added block for 0x%llX!", static_cast<unsigned long long>(address));

	return &inserted;
}

void Live::LiveMemory::FreeBlock(const uint64_t address)
{
	std::lock_guard lock(blocksMutex);

	if (!memoryBlocks.erase(address))
		return;

	Logger::Log(LogLevel::Info, "LIVEMEM", "Deleted block for 0x%llX!", static_cast<unsigned long long>(address));
}
