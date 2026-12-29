#include "Apps/Desktop/Windows/ProcessPicker.hpp"

#include "Core/Base/Platform.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/System/Process.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/Windows/HelloWindow.hpp"

#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/StringUtilities.h>

#include <algorithm>
#include <compare>
#include <string_view>

namespace
{
	struct ProcessRow
	{
		Rml::String name;
		int processId = 0;
		int threadCount = 0;
		Rml::String mainThreadName;
	};

	std::vector<RunningProcess> runningProcesses;
	std::vector<ProcessRow> processRows;
	Rml::String processFilter;
	Rml::String sortColumn = "threads";
	bool sortAscending = false;
	bool showThreadNames = UEDUMPER_LINUX;

	std::weak_ordering CompareIgnoreCase(const std::string_view left, const std::string_view right)
	{
		return std::lexicographical_compare_three_way(
			left.begin(), left.end(), right.begin(), right.end(), [](const unsigned char leftCharacter, const unsigned char rightCharacter) { return std::tolower(leftCharacter) <=> std::tolower(rightCharacter); });
	}

	bool StartsWithIgnoreCase(const std::string_view text, const std::string_view prefix)
	{
		return text.size() >= prefix.size() && CompareIgnoreCase(text.substr(0, prefix.size()), prefix) == 0;
	}

	bool IsShippingBinary(const std::string_view name)
	{
		constexpr std::string_view shippingSuffix = "-shipping";

		const auto match = std::ranges::search(name, shippingSuffix, [](const unsigned char nameCharacter, const unsigned char suffixCharacter) { return std::tolower(nameCharacter) == suffixCharacter; });

		if (match.empty())
			return false;

		const auto shipping = static_cast<size_t>(match.begin() - name.begin());
		const size_t separator = name.substr(0, shipping).rfind('-');

		if (separator == std::string_view::npos)
			return false;

		const std::string_view platform = name.substr(separator + 1, shipping - separator - 1);

		return StartsWithIgnoreCase(platform, "win") || StartsWithIgnoreCase(platform, "linux");
	}

	bool ThreadNamedLikeBinary(const RunningProcess& process)
	{
		constexpr size_t threadNameLimit = 15;
		constexpr std::string_view executableSuffix = ".exe";

		const std::string_view threadName = process.mainThreadName;
		std::string_view binaryName = process.name;

		const bool windowsBinary = binaryName.size() > executableSuffix.size() && CompareIgnoreCase(binaryName.substr(binaryName.size() - executableSuffix.size()), executableSuffix) == 0;

		if (threadName.empty() || !windowsBinary)
			return false;

		binaryName.remove_suffix(executableSuffix.size());

		if (CompareIgnoreCase(threadName, process.name) == 0 || CompareIgnoreCase(threadName, binaryName) == 0)
			return true;

		return threadName.size() == threadNameLimit && StartsWithIgnoreCase(process.name, threadName);
	}

	bool IsLikelyGame(const RunningProcess& process)
	{
		return IsShippingBinary(process.name) || CompareIgnoreCase(process.mainThreadName, "GameThread") == 0 || ThreadNamedLikeBinary(process);
	}

	bool MatchesFilter(const RunningProcess& process, const std::string_view filter)
	{
		if (filter.empty())
			return true;

		return TextHelpers::ContainsIgnoreCase(process.name, filter) || TextHelpers::ContainsIgnoreCase(process.mainThreadName, filter) || std::to_string(process.processId).starts_with(filter);
	}

	std::weak_ordering CompareProcesses(const RunningProcess& left, const RunningProcess& right)
	{
		if (sortColumn == "pid")
			return left.processId <=> right.processId;

		if (sortColumn == "threads")
			return left.threadCount <=> right.threadCount;

		if (sortColumn == "thread_name")
			return CompareIgnoreCase(left.mainThreadName, right.mainThreadName);

		return CompareIgnoreCase(left.name, right.name);
	}

	void RefreshRows()
	{
		const auto filter = Rml::StringUtilities::StripWhitespace(processFilter);

		std::ranges::stable_sort(runningProcesses, [](const RunningProcess& left, const RunningProcess& right)
		{
			const bool leftGame = IsLikelyGame(left);
			const bool rightGame = IsLikelyGame(right);

			if (leftGame != rightGame)
				return leftGame;

			const auto ordering = CompareProcesses(left, right);

			return sortAscending ? ordering < 0 : ordering > 0;
		});

		processRows.clear();

		for (const auto& process : runningProcesses)
		{
			if (MatchesFilter(process, filter))
				processRows.push_back({ process.name, static_cast<int>(process.processId), process.threadCount, process.mainThreadName });
		}

		State::Dirty("picker_rows");
		State::Dirty("picker_count_text");
	}

	void RefreshProcesses()
	{
		runningProcesses = Process::List();
		std::erase_if(runningProcesses, [](const RunningProcess& process) { return process.system; });

		RefreshRows();
	}

	void PickerAction(Rml::DataModelHandle model, Rml::Event&, const Rml::VariantList& arguments)
	{
		if (arguments.empty())
			return;

		const auto action = arguments[0].Get<Rml::String>();

		if (action == "open")
		{
			processFilter.clear();
			model.DirtyVariable("picker_filter");

			RefreshProcesses();
			State::OpenDialog("processes");
		}
		else if (action == "refresh")
			RefreshProcesses();
		else if (action == "sort" && arguments.size() > 1)
		{
			const auto column = arguments[1].Get<Rml::String>();

			sortAscending = column == sortColumn ? !sortAscending : column != "threads";
			sortColumn = column;

			model.DirtyVariable("picker_sort");
			model.DirtyVariable("picker_ascending");

			RefreshRows();
		}
		else if (action == "pick" && arguments.size() > 1)
		{
			const int index = arguments[1].Get<int>();
			if (index < 0 || index >= static_cast<int>(processRows.size()))
				return;

			const auto chosenProcess = processRows[static_cast<size_t>(index)];

			State::CloseDialog();
			HelloWindow::AttachProcess(static_cast<uint32_t>(chosenProcess.processId));
		}
	}
}

void ProcessPicker::Bind(Rml::DataModelConstructor& constructor)
{
	if (auto handle = constructor.RegisterStruct<ProcessRow>())
	{
		handle.RegisterMember("name", &ProcessRow::name);
		handle.RegisterMember("pid", &ProcessRow::processId);
		handle.RegisterMember("threads", &ProcessRow::threadCount);
		handle.RegisterMember("thread_name", &ProcessRow::mainThreadName);
	}

	constructor.RegisterArray<std::vector<ProcessRow>>();

	constructor.Bind("picker_rows", &processRows);
	constructor.Bind("picker_filter", &processFilter);
	constructor.Bind("picker_sort", &sortColumn);
	constructor.Bind("picker_ascending", &sortAscending);
	constructor.Bind("show_thread_names", &showThreadNames);

	constructor.BindFunc("picker_count_text", [](Rml::Variant& value) { value = std::to_string(processRows.size()) + " of " + std::to_string(runningProcesses.size()) + " processes"; });

	constructor.BindEventCallback("picker", &PickerAction);
}

void ProcessPicker::Update(Rml::DataModelHandle model)
{
	if (model.IsVariableDirty("picker_filter"))
		RefreshRows();
}
