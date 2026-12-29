#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>

#if defined(_WIN32)
#define UEDUMPER_WINDOWS 1
#define UEDUMPER_LINUX   0
#elif defined(__linux__)
#define UEDUMPER_WINDOWS 0
#define UEDUMPER_LINUX   1
#else
#error "UEDumper supports Windows and Linux only"
#endif

#if defined(__GNUC__) || defined(__clang__)
#define UEDUMPER_PRINTF_FORMAT(formatIndex, firstArgument) __attribute__((format(printf, formatIndex, firstArgument)))
#else
#define UEDUMPER_PRINTF_FORMAT(formatIndex, firstArgument)
#endif

namespace Platform
{
	inline std::tm LocalTime(const std::time_t time)
	{
		std::tm result{};

#if UEDUMPER_WINDOWS
		localtime_s(&result, &time);
#else
		localtime_r(&time, &result);
#endif

		return result;
	}
}
