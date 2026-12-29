#include "Apps/Desktop/Windows/LogWindow.hpp"

#include "Core/Base/Logger.hpp"
#include "Apps/Desktop/Interface.hpp"
#include "Apps/Desktop/Platform/Window.hpp"
#include "Apps/Desktop/Settings.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/VirtualList.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Event.h>

#include <algorithm>
#include <format>
#include <optional>
#include <string>

namespace
{
	struct LogLine
	{
		int index = 0;
		Rml::String time;
		Rml::String origin;
		Rml::String message;
		Rml::String level;
		int row = 0;
		bool selected = false;
	};

	constexpr float logLineHeight = 20.0f;
	constexpr float minimumDockHeight = 96.0f;
	constexpr float maximumDockShare = 0.7f;

	std::vector<LogLine> logLines;
	int logCount = 0;
	Rml::String lastMessage;
	Rml::String lastMessageText;
	Rml::String lastLevel;

	bool dockCollapsed = false;
	float dockHeight = 220.0f;
	Rml::String dockHeightStyle = "220dp";

	bool autoScroll = true;

	int shownRevision = -1;
	VirtualList logList("log", logLineHeight);

	std::optional<int> selectionAnchor;
	std::optional<int> selectionCursor;
	bool selecting = false;
	bool selectionChanged = false;

	bool IsSelected(const int row)
	{
		if (!selectionAnchor || !selectionCursor)
			return false;

		return row >= std::min(*selectionAnchor, *selectionCursor) && row <= std::max(*selectionAnchor, *selectionCursor);
	}

	void ClearSelection()
	{
		selectionAnchor.reset();
		selectionCursor.reset();
		selecting = false;
		selectionChanged = true;
	}

	void CopyLog()
	{
		const int count = Logger::GetEntryCount();
		if (count == 0)
			return;

		const bool hasSelection = selectionAnchor && selectionCursor;
		const int first = hasSelection ? std::min(*selectionAnchor, *selectionCursor) : 0;
		const int last = hasSelection ? std::min(std::max(*selectionAnchor, *selectionCursor), count - 1) : count - 1;

		std::string text;

		for (const auto& entry : Logger::GetEntries(first, last - first + 1))
			text += std::format("{} [{} - {}]: {}\n", entry.index, entry.time, entry.origin, entry.message);

		State::CopyText(text, hasSelection ? "Copied log selection" : "Copied log");
	}

	void SelectLog(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments)
	{
		if (arguments.empty())
			return;

		const auto action = arguments[0].Get<Rml::String>();

		if (action == "release")
		{
			selecting = false;
			return;
		}

		if (action == "copy")
		{
			CopyLog();
			return;
		}

		if (arguments.size() < 2)
			return;

		const int row = arguments[1].Get<int>();

		if (action == "press")
		{
			if (event.GetParameter<int>("button", 0) != 0)
				return;

			if (event.GetParameter<int>("shift_key", 0) == 0 || !selectionAnchor)
				selectionAnchor = row;

			selectionCursor = row;
			selecting = true;
			selectionChanged = true;
		}
		else if (action == "drag" && selecting && selectionCursor != row)
		{
			selectionCursor = row;
			selectionChanged = true;
		}
	}

	void RefreshVisibleLines()
	{
		const auto first = static_cast<int>(logList.First());
		const auto count = static_cast<int>(logList.Last() - logList.First());

		logLines.clear();

		int row = first;

		for (auto& entry : Logger::GetEntries(first, count))
		{
			logLines.push_back({ entry.index, std::move(entry.time), std::move(entry.origin), std::move(entry.message), Logger::LevelName(entry.level), row, IsSelected(row) });
			row++;
		}
	}

	void RefreshSummary()
	{
		logCount = Logger::GetEntryCount();
		shownRevision = Logger::GetRevision();

		const auto lastEntry = Logger::GetLastEntry();
		lastMessage = lastEntry.origin + " · " + lastEntry.message;
		lastMessageText = lastEntry.message;
		lastLevel = Logger::LevelName(lastEntry.level);
	}

	void SetLogLevel(Rml::DataModelHandle model, Rml::Event&, const Rml::VariantList& arguments)
	{
		Settings::showAllLogLevels = !arguments.empty() && arguments[0].Get<bool>();

		Logger::SetLogLevel(Settings::showAllLogLevels ? LogLevel::All : LogLevel::Normal);

		ClearSelection();

		model.DirtyVariable("log_show_all");
	}

	void ExportLogCallback(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
	{
		LogWindow::ExportLog();
	}
}

void LogWindow::Bind(Rml::DataModelConstructor& constructor)
{
	if (auto lineHandle = constructor.RegisterStruct<LogLine>())
	{
		lineHandle.RegisterMember("index", &LogLine::index);
		lineHandle.RegisterMember("time", &LogLine::time);
		lineHandle.RegisterMember("origin", &LogLine::origin);
		lineHandle.RegisterMember("message", &LogLine::message);
		lineHandle.RegisterMember("level", &LogLine::level);
		lineHandle.RegisterMember("row", &LogLine::row);
		lineHandle.RegisterMember("selected", &LogLine::selected);
	}

	constructor.RegisterArray<std::vector<LogLine>>();

	constructor.Bind("log_entries", &logLines);
	constructor.Bind("log_count", &logCount);
	constructor.Bind("last_message", &lastMessage);
	constructor.Bind("last_message_text", &lastMessageText);
	constructor.Bind("last_level", &lastLevel);
	constructor.Bind("dock_collapsed", &dockCollapsed);
	constructor.Bind("dock_height", &dockHeightStyle);
	constructor.Bind("log_show_all", &Settings::showAllLogLevels);
	constructor.Bind("auto_scroll", &autoScroll);

	logList.Bind(constructor, "log_top", "log_bottom");

	constructor.BindEventCallback("set_log_level", &SetLogLevel);
	constructor.BindEventCallback("export_log", &ExportLogCallback);
	constructor.BindEventCallback("log_select", &SelectLog);
}

bool LogWindow::HandleKey(Rml::Event& event)
{
	auto* context = Interface::GetContext();
	const Rml::Element* focus = context ? context->GetFocusElement() : nullptr;

	while (focus && focus->GetId() != "log")
		focus = focus->GetParentNode();

	if (!focus)
		return false;

	const auto key = static_cast<Rml::Input::KeyIdentifier>(event.GetParameter<int>("key_identifier", 0));
	const bool controlDown = event.GetParameter<int>("ctrl_key", 0) != 0;

	if (controlDown && key == Rml::Input::KI_C)
	{
		CopyLog();
		return true;
	}

	if (controlDown && key == Rml::Input::KI_A)
	{
		const int count = Logger::GetEntryCount();
		if (count == 0)
			return true;

		selectionAnchor = 0;
		selectionCursor = count - 1;
		selectionChanged = true;
		return true;
	}

	if (!controlDown && key == Rml::Input::KI_ESCAPE && selectionAnchor)
	{
		ClearSelection();
		return true;
	}

	return false;
}

void LogWindow::ExportLog()
{
	const auto path = Window::GetBaseDirectory() / "log.txt";

	if (!Logger::ExportToFile(path))
	{
		Logger::Log(LogLevel::Error, "LOGWINDOW", "Could not write %s", path.string().c_str());
		return;
	}

	Logger::Log(LogLevel::Info, "LOGWINDOW", "Saved log to %s!", path.string().c_str());
	State::ShowToast("Saved log.txt");
}

void LogWindow::Update(Rml::DataModelHandle model)
{
	if ((model.IsVariableDirty("dock_collapsed") || model.IsVariableDirty("auto_scroll")) && autoScroll)
		logList.ScrollToEnd();

	const bool logChanged = Logger::GetRevision() != shownRevision;

	if (logChanged)
	{
		RefreshSummary();

		if (autoScroll)
			logList.ScrollToEnd();

		model.DirtyVariable("log_count");
		model.DirtyVariable("last_message");
		model.DirtyVariable("last_message_text");
		model.DirtyVariable("last_level");
	}

	if (!logList.Update(static_cast<size_t>(logCount)) && !logChanged && !selectionChanged)
		return;

	selectionChanged = false;

	RefreshVisibleLines();

	model.DirtyVariable("log_entries");
}

void LogWindow::ResizeDock(Rml::DataModelHandle model, const float mouseY)
{
	const auto* context = Interface::GetContext();

	const float pixelRatio = context->GetDensityIndependentPixelRatio();
	const float contextHeight = static_cast<float>(context->GetDimensions().y) / pixelRatio;

	const float requestedHeight = contextHeight - mouseY / pixelRatio;
	const float maximumHeight = std::max(minimumDockHeight, contextHeight * maximumDockShare);

	dockHeight = std::clamp(requestedHeight, minimumDockHeight, maximumHeight);
	dockHeightStyle = std::format("{}dp", static_cast<int>(dockHeight));

	model.DirtyVariable("dock_height");
}
