#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct DumpProgress
{
	using Clock = std::chrono::steady_clock;

	struct Step
	{
		std::string text;
		Clock::time_point startTime;
	};

	std::atomic<int64_t> done = 0;
	std::atomic<int64_t> total = 0;
	std::atomic<int> phase = 0;
	std::atomic<bool> cancelRequested = false;

	void Reset();

	void Begin(const int64_t newTotal)
	{
		done = 0;
		total = newTotal;
	}

	void BeginPhase(int newPhase, int64_t newTotal);

	void BeginStep(const std::string& text);

	[[nodiscard]] std::vector<Step> Steps() const;

	void Advance(const int64_t amount = 1) { done += amount; }

	void Finish() { done = total.load(); }

	[[nodiscard]] bool IsCancelled() const { return cancelRequested; }

	[[nodiscard]] static DumpProgress* Current();

	static void ReportStep(const std::string& text);

	static void ReportCount(int64_t newDone, int64_t newTotal);

	[[nodiscard]] static bool IsCurrentCancelled();

	class Scope
	{
	public:
		explicit Scope(DumpProgress& progress);

		Scope(const Scope&) = delete;

		Scope& operator=(const Scope&) = delete;

		~Scope();

	private:
		DumpProgress* previous = nullptr;
	};

private:
	mutable std::mutex stepsMutex;
	std::vector<Step> steps;
};
