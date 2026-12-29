#include "Apps/Desktop/Windows/HelloWindow.hpp"

#include "Core/Base/Logger.hpp"
#include "Apps/Desktop/Automation.hpp"
#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/Workspace.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/Windows/DumpWindow.hpp"
#include "Apps/Desktop/Windows/EngineConfigDialog.hpp"

#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/StringUtilities.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>

namespace
{
	Rml::String projectInput;
	Rml::String projectError;
	bool createdProjectFolder = false;
	Rml::String processMode = "name";
	bool processIdInHex = true;
	Rml::String processValue;
	Rml::String processError;

	bool CanCreateProject()
	{
		return !Rml::StringUtilities::StripWhitespace(projectInput).empty();
	}

	bool IsDigitString(const Rml::String& text, const bool allowHex)
	{
		return std::ranges::all_of(text, [allowHex](const char character) { return allowHex ? std::isxdigit(static_cast<unsigned char>(character)) : std::isdigit(static_cast<unsigned char>(character)); });
	}

	void CreateProject(Rml::DataModelHandle model, Rml::Event&, const Rml::VariantList&)
	{
		if (!CanCreateProject())
			return;

		const auto name = Rml::StringUtilities::StripWhitespace(projectInput);

		if (name.find_first_of("<>:\"/\\|?*") != Rml::String::npos || name == "." || name == "..")
		{
			projectError = "Couldn't create the folder. The project may already exist, or the name isn't a valid folder name.";
			model.DirtyVariable("project_error");
			return;
		}

		const auto directory = Session::ProjectsDirectory() / name;

		std::error_code errorCode;
		createdProjectFolder = std::filesystem::create_directories(directory, errorCode);

		if (errorCode)
		{
			projectError = "Couldn't create the folder: " + errorCode.message();
			model.DirtyVariable("project_error");
			return;
		}

		projectError.clear();

		Session::SetProjectDirectory(directory);
		State::projectName = name;
		State::projectCreated = true;

		model.DirtyAllVariables();

		Logger::Log(LogLevel::Info, "ENGINESETTINGS", "Created project folder %s", State::ProjectFolder().c_str());
	}

	void ChangeProject(Rml::DataModelHandle model, Rml::Event&, const Rml::VariantList&)
	{
		if (Session::IsBusy())
		{
			State::ShowToast("Wait for the running task to finish");
			return;
		}

		if (createdProjectFolder)
		{
			std::error_code errorCode;
			std::filesystem::remove(Session::ProjectDirectory(), errorCode);
		}

		createdProjectFolder = false;
		projectInput = State::projectName;

		Session::SetProjectDirectory({});
		State::projectName.clear();
		State::projectCreated = false;

		model.DirtyAllVariables();
	}

	void FindProcess(Rml::DataModelHandle model, Rml::Event&, const Rml::VariantList&)
	{
		const auto value = Rml::StringUtilities::StripWhitespace(processValue);
		const bool useProcessId = processMode == "pid";

		model.DirtyVariable("process_error");

		if (value.empty())
		{
			processError = useProcessId ? "Enter a process ID." : "Enter the name of the game executable.";
			return;
		}

		if (useProcessId && !IsDigitString(value, processIdInHex))
		{
			processError = processIdInHex ? "Use hexadecimal digits only." : "Use decimal digits only.";
			return;
		}

		uint32_t processId = 0;

		if (useProcessId)
		{
			const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), processId, processIdInHex ? 16 : 10);

			if (error != std::errc())
			{
				processError = "That process ID is too large.";
				return;
			}
		}
		else
		{
			processId = Process::Find(value);

			if (!processId)
			{
				processError = "No running process is called " + value + ".";
				return;
			}
		}

		HelloWindow::AttachProcess(processId);
	}

	void ChangeProcess(Rml::DataModelHandle model, Rml::Event&, const Rml::VariantList&)
	{
		if (Session::IsBusy() || EngineConfigDialog::IsFinding())
		{
			State::ShowToast("Wait for the running task to finish");
			return;
		}

		if (Automation::RefuseWhileToolRuns())
			return;

		Session::DetachProcess();
		processError.clear();

		model.DirtyAllVariables();

		Logger::Log(LogLevel::Info, "MEMORY", "Detached from the game");
	}

	void StartDump(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
	{
		if (!State::projectCreated || !Session::CanDump() || Session::IsBusy() || EngineConfigDialog::IsFinding())
			return;

		if (Automation::RefuseWhileToolRuns())
			return;

		Logger::Log(LogLevel::Info, "MAIN", "Target application: %s", State::process->Name().c_str());

		DumpWindow::Start();
	}
}

void HelloWindow::Bind(Rml::DataModelConstructor& constructor)
{
	constructor.Bind("project_input", &projectInput);
	constructor.Bind("project_error", &projectError);
	constructor.Bind("process_mode", &processMode);
	constructor.Bind("process_hex", &processIdInHex);
	constructor.Bind("process_value", &processValue);
	constructor.Bind("process_error", &processError);

	constructor.BindFunc("can_create", [](Rml::Variant& value) { value = CanCreateProject(); });
	constructor.BindFunc("can_dump", [](Rml::Variant& value) { value = State::projectCreated && Session::CanDump(); });
	constructor.BindFunc("config_unreadable", [](Rml::Variant& value) { value = Session::GetConfigSource() == Session::ConfigSource::Unreadable; });

	constructor.BindFunc("process_placeholder", [](Rml::Variant& value)
	{
		if (processMode == "name")
			value = Rml::String("UEGame-Win64-Shipping.exe");
		else
			value = Rml::String(processIdInHex ? "4A2C" : "18988");
	});

	constructor.BindEventCallback("create_project", &CreateProject);
	constructor.BindEventCallback("change_project", &ChangeProject);
	constructor.BindEventCallback("find_process", &FindProcess);
	constructor.BindEventCallback("change_process", &ChangeProcess);
	constructor.BindEventCallback("start_dump", &StartDump);
}

void HelloWindow::Update(Rml::DataModelHandle model)
{
	if (model.IsVariableDirty("project_input"))
		model.DirtyVariable("can_create");

	if (model.IsVariableDirty("process_mode") || model.IsVariableDirty("process_hex"))
		model.DirtyVariable("process_placeholder");
}

void HelloWindow::Reset()
{
	createdProjectFolder = false;
	projectInput.clear();
	projectError.clear();
	processValue.clear();
	processError.clear();
}

void HelloWindow::AttachProcess(const uint32_t processId)
{
	if (Automation::RefuseWhileToolRuns())
		return;

	auto attached = Process::Attach(processId);

	if (!attached)
	{
		processError = Process::Describe(attached.error());
		State::Model().DirtyVariable("process_error");

		Logger::Log(LogLevel::Error, "MEMORY", "Couldn't attach to PID %u: %s", processId, processError.c_str());
		return;
	}

	processError.clear();
	State::process = std::move(*attached);

	Session::LoadConfigFor(*State::process);

	State::Model().DirtyAllVariables();

	const auto& mainModule = State::process->MainModule();

	Logger::Log(LogLevel::Info, "MEMORY", "Attached to %s (PID %s)", State::process->Name().c_str(), Workspace::Hex(processId, 5).c_str());

	Logger::Log(LogLevel::Info, "MEMORY", "Main module %s at %s, size %s", mainModule.name.c_str(), Workspace::Hex(mainModule.baseAddress, 12).c_str(), Workspace::Hex(mainModule.size).c_str());
}
