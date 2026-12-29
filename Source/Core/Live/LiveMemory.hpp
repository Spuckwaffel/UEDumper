#pragma once

#include "Core/System/Process.hpp"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <mutex>
#include <span>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace Live
{
	class LiveMemory
	{
	public:
		static constexpr std::chrono::milliseconds updateInterval{ 500 };

		struct MemoryBlock
		{
			uint64_t gameAddress = 0;
			std::vector<std::byte> buffer;
			int usageCounter = 0;
			std::time_t updateTimeStamp = 0;

			[[nodiscard]] bool IsValid() const { return updateTimeStamp != 0; }

			template <typename T>
			[[nodiscard]] T Read(const int offset) const
			{
				static_assert(std::is_trivially_copyable_v<T>);

				T value{};
				if (offset < 0 || static_cast<size_t>(offset) + sizeof(T) > buffer.size())
					return value;

				std::memcpy(&value, buffer.data() + offset, sizeof(T));

				return value;
			}

			template <typename T>
			void Write(const int offset, const T& data)
			{
				static_assert(std::is_trivially_copyable_v<T>);

				if (offset < 0 || static_cast<size_t>(offset) + sizeof(T) > buffer.size())
					return;

				std::memcpy(buffer.data() + offset, &data, sizeof(T));
			}

			[[nodiscard]] std::span<const std::byte> Bytes(const int offset, const int count) const
			{
				if (offset < 0 || count < 0 || static_cast<size_t>(offset) + static_cast<size_t>(count) > buffer.size())
					return {};

				return { buffer.data() + offset, static_cast<size_t>(count) };
			}
		};

		explicit LiveMemory(const Process& process);

		LiveMemory(const LiveMemory&) = delete;

		LiveMemory& operator=(const LiveMemory&) = delete;

		~LiveMemory();

		void Start();

		void Stop();

		MemoryBlock* AddBlock(uint64_t address, int size);

		void FreeBlock(uint64_t address);

		void Refresh();

	private:
		void Run(const std::stop_token& stopToken);

		const Process& process;
		std::unordered_map<uint64_t, MemoryBlock> memoryBlocks;
		std::mutex blocksMutex;
		std::mutex sleepMutex;
		std::condition_variable_any sleepCondition;
		std::jthread worker;
	};
}
