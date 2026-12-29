#include "Apps/Desktop/Windows/DumpWindow.hpp"

#include "Apps/Desktop/Automation.hpp"
#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/Windows/EditorWindow.hpp"
#include "Apps/Desktop/Workspace.hpp"
#include "Core/Base/Logger.hpp"

#include <RmlUi/Core/Event.h>

#include <array>
#include <chrono>
#include <format>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	using Clock = std::chrono::steady_clock;

	struct StageRow
	{
		Rml::String label;
		Rml::String state;
		Rml::String counter;
		Rml::String width;
		bool isBusy = false;

		bool operator==(const StageRow& other) const = default;
	};

	struct StepRow
	{
		Rml::String text;
		Rml::String time;
		bool isDone = false;

		bool operator==(const StepRow& other) const = default;
	};

	constexpr std::array<const char*, 4> stageLabels{
		"Setting up the engine",
		"Checking names",
		"Grouping objects",
		"Generating packages",
	};

	std::vector<StageRow> stageRows;
	std::vector<StepRow> stepRows;
	std::vector<Clock::time_point> phaseStarts;
	Rml::String elapsedText = "00:00";
	Rml::String errorMessage;
	Rml::String failedStageLabel;
	Rml::String problemText;

	bool running = false;
	bool failed = false;
	bool cancelling = false;
	int failedPhase = 0;
	Clock::time_point startTime;

	Rml::String DurationText(const Clock::duration duration)
	{
		const auto seconds = std::chrono::duration<double>(duration).count();

		return seconds < 60 ? std::format("{:.1f} s", seconds) : std::format("{}:{:02} min", static_cast<int>(seconds) / 60, static_cast<int>(seconds) % 60);
	}

	void TrackPhase(const int phase, const Clock::time_point now)
	{
		while (static_cast<int>(phaseStarts.size()) <= phase)
			phaseStarts.push_back(now);
	}

	std::vector<StepRow> ReadStepRows(const DumpProgress& progress, const Clock::time_point now)
	{
		constexpr size_t maximumRows = 6;

		const auto steps = progress.Steps();
		const size_t first = steps.size() > maximumRows ? steps.size() - maximumRows : 0;

		std::vector<StepRow> rows;

		for (size_t index = first; index < steps.size(); index++)
		{
			const bool isDone = index + 1 < steps.size();
			const auto endTime = isDone ? steps[index + 1].startTime : now;

			rows.push_back({ steps[index].text, DurationText(endTime - steps[index].startTime), isDone });
		}

		return rows;
	}

	void RefreshStages()
	{
		const auto now = Clock::now();
		const auto& progress = Session::Progress();
		const int currentPhase = failed ? failedPhase : progress.phase.load();
		const int64_t done = progress.done;
		const int64_t total = progress.total;

		TrackPhase(currentPhase, now);

		std::vector<StageRow> rows;

		for (int index = 0; index < static_cast<int>(stageLabels.size()); index++)
		{
			StageRow row{ .label = stageLabels[index], .state = "pending", .counter = "Waiting", .width = "0%" };

			if (index < currentPhase)
			{
				row.state = "done";
				row.counter = DurationText(phaseStarts[static_cast<size_t>(index) + 1] - phaseStarts[static_cast<size_t>(index)]);
				row.width = "100%";
			}
			else if (index == currentPhase && failed)
			{
				row.state = "failed";
				row.counter = "Failed";
			}
			else if (index == currentPhase)
			{
				const int percent = total > 0 ? static_cast<int>(std::min<int64_t>(100, done * 100 / total)) : 0;

				row.state = "active";
				row.isBusy = total <= 1;
				row.counter = row.isBusy ? DurationText(now - phaseStarts.back()) : index == 0 ? std::format("{}%", percent) : Workspace::FormatCount(done) + " / " + Workspace::FormatCount(total);
				row.width = std::format("{}%", percent);
			}

			rows.push_back(std::move(row));
		}

		if (rows != stageRows)
		{
			stageRows = std::move(rows);
			State::Dirty("dump_stages");
		}

		auto newStepRows = failed ? std::vector<StepRow>{} : ReadStepRows(progress, now);

		if (newStepRows != stepRows)
		{
			stepRows = std::move(newStepRows);
			State::Dirty("dump_steps");
		}
	}

	void FinishDump(const bool succeeded, const std::string& error)
	{
		running = false;

		if (!succeeded && cancelling)
		{
			Session::BeginDump();
			State::SetScreen("start");
			State::ShowToast("Dump cancelled");
			return;
		}

		if (!succeeded)
		{
			failed = true;
			failedPhase = Session::Progress().phase;
			errorMessage = error;
			failedStageLabel = stageLabels[static_cast<size_t>(failedPhase)];

			Logger::Log(LogLevel::Error, "DUMP", "%s", error.c_str());

			if (const auto* problem = Session::DumpProblem())
			{
				problemText = EngineChecks::Describe(problem->checks);

				std::istringstream lines(problemText);

				for (std::string line; std::getline(lines, line);)
					Logger::Log(LogLevel::Info, "DUMP", "%s", line.c_str());
			}

			RefreshStages();
			State::SetScreen("failed");
			return;
		}

		Session::PublishDump();

		Logger::Log(LogLevel::Info, "DUMP", "Dumped %zu packages in %s", Workspace::Packages().size(), elapsedText.c_str());

		State::offline = false;

		EditorWindow::Reset();
		State::SetScreen("editor");
	}

	void Run(const bool ignoreProblem)
	{
		running = true;
		failed = false;
		failedPhase = 0;
		startTime = Clock::now();
		elapsedText = "00:00";
		errorMessage.clear();
		problemText.clear();

		cancelling = false;
		State::Dirty("dump_cancelling");

		State::SetScreen("dumping");

		Session::RunJob([ignoreProblem](DumpProgress& progress, std::string& error) { return Session::CreateEngine(progress, error, ignoreProblem) && Session::GeneratePackages(progress, error); }, &FinishDump);

		stageRows.clear();
		stepRows.clear();
		phaseStarts.clear();
		RefreshStages();
	}

	void CancelDump(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
	{
		cancelling = true;
		Session::CancelJob();

		State::Dirty("dump_cancelling");
	}

	void ContinueDump(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
	{
		if (Automation::RefuseWhileToolRuns())
			return;

		DumpWindow::Continue(!arguments.empty() && arguments[0].Get<Rml::String>() == "ignore");
	}

	void CopyReport(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
	{
		const auto* problem = Session::DumpProblem();

		if (problem && State::process)
			State::CopyText(DumpRepair::Report(*State::process, *problem, Session::DumpSetup(), Session::ConfigDirectory()), "Copied the report");
	}

	void CopyPrompt(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
	{
		const auto* problem = Session::DumpProblem();
		if (!problem || !State::process)
			return;

		const bool wasOff = Automation::EnableServer();
		const auto prompt = DumpRepair::Prompt(*State::process, *problem, Session::DumpSetup(), Session::ConfigDirectory(), Automation::ServerAddress());

		State::CopyText(prompt, wasOff ? "Copied the prompt and turned on the MCP server" : "Copied the prompt");
	}

	void BackToStart(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
	{
		failed = false;
		Session::BeginDump();

		State::SetScreen("start");
	}
}

void DumpWindow::Bind(Rml::DataModelConstructor& constructor)
{
	if (auto stageHandle = constructor.RegisterStruct<StageRow>())
	{
		stageHandle.RegisterMember("label", &StageRow::label);
		stageHandle.RegisterMember("state", &StageRow::state);
		stageHandle.RegisterMember("counter", &StageRow::counter);
		stageHandle.RegisterMember("width", &StageRow::width);
		stageHandle.RegisterMember("busy", &StageRow::isBusy);
	}

	if (auto stepHandle = constructor.RegisterStruct<StepRow>())
	{
		stepHandle.RegisterMember("text", &StepRow::text);
		stepHandle.RegisterMember("time", &StepRow::time);
		stepHandle.RegisterMember("done", &StepRow::isDone);
	}

	constructor.RegisterArray<std::vector<StageRow>>();
	constructor.RegisterArray<std::vector<StepRow>>();

	constructor.Bind("dump_stages", &stageRows);
	constructor.Bind("dump_steps", &stepRows);
	constructor.Bind("dump_cancelling", &cancelling);
	constructor.Bind("dump_elapsed", &elapsedText);
	constructor.Bind("dump_error", &errorMessage);
	constructor.Bind("dump_failed_stage", &failedStageLabel);
	constructor.Bind("dump_problem", &problemText);

	constructor.BindFunc("dump_paused", [](Rml::Variant& value) { value = !Session::IsBusy() && Session::DumpProblem() != nullptr; });

	constructor.BindFunc("dump_can_ignore", [](Rml::Variant& value)
	{
		const auto* problem = Session::IsBusy() ? nullptr : Session::DumpProblem();
		value = problem && problem->canContinueAnyway;
	});

	constructor.BindEventCallback("dump_back", &BackToStart);
	constructor.BindEventCallback("dump_cancel", &CancelDump);
	constructor.BindEventCallback("dump_continue", &ContinueDump);
	constructor.BindEventCallback("dump_copy_report", &CopyReport);
	constructor.BindEventCallback("dump_copy_prompt", &CopyPrompt);
}

void DumpWindow::Update()
{
	if (!running)
		return;

	const auto elapsedSeconds = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - startTime).count();
	auto newElapsedText = std::format("{:02}:{:02}", elapsedSeconds / 60, elapsedSeconds % 60);

	if (newElapsedText != elapsedText)
	{
		elapsedText = std::move(newElapsedText);
		State::Dirty("dump_elapsed");
	}

	RefreshStages();
}

void DumpWindow::Start()
{
	Session::BeginDump();
	Run(false);
}

bool DumpWindow::Continue(const bool ignoreProblem)
{
	if (Session::IsBusy() || !Session::DumpProblem())
		return false;

	Run(ignoreProblem);
	return true;
}
