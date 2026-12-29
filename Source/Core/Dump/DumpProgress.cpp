#include "Core/Dump/DumpProgress.hpp"

namespace
{
	thread_local DumpProgress* currentProgress = nullptr;
}

void DumpProgress::Reset()
{
	cancelRequested = false;

	BeginPhase(0, 0);
}

void DumpProgress::BeginPhase(const int newPhase, const int64_t newTotal)
{
	{
		const std::scoped_lock lock(stepsMutex);
		steps.clear();
	}

	phase = newPhase;
	Begin(newTotal);
}

void DumpProgress::BeginStep(const std::string& text)
{
	{
		const std::scoped_lock lock(stepsMutex);

		if (!steps.empty() && steps.back().text == text)
			return;

		steps.push_back({ text, Clock::now() });
	}

	Begin(0);
}

std::vector<DumpProgress::Step> DumpProgress::Steps() const
{
	const std::scoped_lock lock(stepsMutex);

	return steps;
}

DumpProgress* DumpProgress::Current()
{
	return currentProgress;
}

void DumpProgress::ReportStep(const std::string& text)
{
	if (currentProgress)
		currentProgress->BeginStep(text);
}

void DumpProgress::ReportCount(const int64_t newDone, const int64_t newTotal)
{
	if (!currentProgress)
		return;

	currentProgress->total = newTotal;
	currentProgress->done = newDone;
}

bool DumpProgress::IsCurrentCancelled()
{
	return currentProgress && currentProgress->IsCancelled();
}

DumpProgress::Scope::Scope(DumpProgress& progress) : previous(currentProgress)
{
	currentProgress = &progress;
}

DumpProgress::Scope::~Scope()
{
	currentProgress = previous;
}
