#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

class Memory
{
public:
	enum class AttachError
	{
		NotFound,
		AccessDenied,
		NoMainModule,
	};

	using ReadHandler = std::function<bool(uint64_t address, void* buffer, size_t size)>;

	using WriteHandler = std::function<bool(uint64_t address, const void* buffer, size_t size)>;

	static uint32_t FindProcess(std::string_view processName);

	static std::expected<void, AttachError> Attach(uint32_t processId);

	static std::expected<void, AttachError> Attach(std::string_view processName);

	static void Detach();

	static const char* Describe(AttachError error);

	static void SetHandlers(ReadHandler readHandler, WriteHandler writeHandler);

	[[nodiscard]] static bool IsAttached();

	[[nodiscard]] static uint32_t ProcessId();

	[[nodiscard]] static const std::string& ProcessName();

	[[nodiscard]] static uint64_t BaseAddress();

	[[nodiscard]] static uint64_t ModuleBaseAddress(std::string_view moduleName);

	[[nodiscard]] static uint64_t ReadCount();

	[[nodiscard]] static uint64_t WriteCount();

	static bool Read(uint64_t address, void* buffer, size_t size);

	static bool Write(uint64_t address, const void* buffer, size_t size);

	template <typename T>
	static T Read(const uint64_t address)
	{
		static_assert(std::is_trivially_copyable_v<T>, "Memory::Read needs a trivially copyable type");

		T value{};
		Read(address, &value, sizeof(T));

		return value;
	}

	template <typename T>
	static T Read(const void* address)
	{
		return Read<T>(reinterpret_cast<uint64_t>(address));
	}

	template <typename T>
	static std::vector<T> ReadArray(const uint64_t address, const size_t count)
	{
		static_assert(std::is_trivially_copyable_v<T>, "Memory::ReadArray needs a trivially copyable type");

		std::vector<T> values(count);

		if (count)
			Read(address, values.data(), count * sizeof(T));

		return values;
	}

	template <typename T>
	static bool Write(const uint64_t address, const T& value)
	{
		static_assert(std::is_trivially_copyable_v<T>, "Memory::Write needs a trivially copyable type");

		return Write(address, &value, sizeof(T));
	}

	template <typename T>
	static bool Write(void* address, const T& value)
	{
		return Write<T>(reinterpret_cast<uint64_t>(address), value);
	}
};
