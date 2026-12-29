#include "Apps/Desktop/Windows/ProjectPicker.hpp"

#include "Apps/Desktop/Automation.hpp"
#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/Windows/EditorWindow.hpp"
#include "Apps/Desktop/Workspace.hpp"
#include "Core/Base/Logger.hpp"

#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/StringUtilities.h>

#include <algorithm>
#include <chrono>
#include <format>

namespace
{
	struct ProjectRow
	{
		Rml::String name;
		Rml::String saved;
		std::filesystem::path path;
		std::filesystem::file_time_type savedTime;
	};

	std::vector<ProjectRow> projectRows;
	Rml::String pathInput;
	Rml::String loadError;

	Rml::String FormatSavedTime(const std::filesystem::file_time_type savedTime)
	{
		const auto systemTime = std::chrono::clock_cast<std::chrono::system_clock>(savedTime);

		return std::format("{:%Y-%m-%d %H:%M}", std::chrono::floor<std::chrono::minutes>(systemTime));
	}

	void ScanProjects()
	{
		projectRows.clear();

		std::error_code errorCode;

		for (const auto& folder : std::filesystem::directory_iterator(Session::ProjectsDirectory(), errorCode))
		{
			if (!folder.is_directory(errorCode))
				continue;

			for (const auto& file : std::filesystem::directory_iterator(folder.path(), errorCode))
			{
				if (file.path().extension() != ".uedproj")
					continue;

				const auto savedTime = file.last_write_time(errorCode);

				projectRows.push_back({
					.name = folder.path().filename().string(),
					.saved = FormatSavedTime(savedTime),
					.path = file.path(),
					.savedTime = savedTime,
				});
			}
		}

		std::ranges::sort(projectRows, std::ranges::greater{}, &ProjectRow::savedTime);
	}

	void ProjectAction(Rml::DataModelHandle model, Rml::Event&, const Rml::VariantList& arguments)
	{
		if (arguments.empty())
			return;

		const auto action = arguments[0].Get<Rml::String>();

		if (action == "pick" && arguments.size() > 1)
		{
			const auto index = arguments[1].Get<int>();

			if (index >= 0 && index < static_cast<int>(projectRows.size()))
				ProjectPicker::Load(projectRows[static_cast<size_t>(index)].path);
		}
		else if (action == "load_path")
		{
			const auto path = std::filesystem::path(Rml::StringUtilities::StripWhitespace(pathInput));

			std::error_code errorCode;

			if (path.empty() || !std::filesystem::is_regular_file(path, errorCode))
			{
				loadError = "No file at that path.";
				model.DirtyVariable("project_load_error");
				return;
			}

			ProjectPicker::Load(path);
		}
	}
}

void ProjectPicker::Bind(Rml::DataModelConstructor& constructor)
{
	if (auto rowHandle = constructor.RegisterStruct<ProjectRow>())
	{
		rowHandle.RegisterMember("name", &ProjectRow::name);
		rowHandle.RegisterMember("saved", &ProjectRow::saved);
	}

	constructor.RegisterArray<std::vector<ProjectRow>>();

	constructor.Bind("project_rows", &projectRows);
	constructor.Bind("project_path_input", &pathInput);
	constructor.Bind("project_load_error", &loadError);

	constructor.BindEventCallback("projects", &ProjectAction);
}

void ProjectPicker::Open()
{
	ScanProjects();

	loadError.clear();

	State::Dirty("project_rows");
	State::Dirty("project_load_error");
	State::OpenDialog("projects");
}

void ProjectPicker::Load(const std::filesystem::path& path)
{
	if (Automation::RefuseWhileToolRuns())
		return;

	Logger::Log(LogLevel::Info, "PROJECT", "Loading project %s", path.string().c_str());

	State::RunProcessing("Loading project", [path](DumpProgress&, std::string& error) { return Session::LoadProject(path, error); }, [path]
	{
		State::projectName = path.stem().string();
		State::projectCreated = true;
		State::offline = true;

		Session::PublishDump();

		Logger::Log(LogLevel::Info, "PROJECT", "Project loaded: %zu packages", Workspace::Packages().size());

		EditorWindow::Reset();
		State::SetScreen("editor");
	});
}
