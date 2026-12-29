#include "Apps/Desktop/Windows/MenuBar.hpp"

#include "Core/Base/Logger.hpp"
#include "Apps/Desktop/Automation.hpp"
#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/Windows/DumpspaceAccess.hpp"
#include "Apps/Desktop/Windows/DumpspaceUploadDialog.hpp"
#include "Apps/Desktop/Windows/EngineConfigDialog.hpp"
#include "Apps/Desktop/Windows/GenerateDialog.hpp"
#include "Apps/Desktop/Windows/ProjectPicker.hpp"
#include "Apps/Desktop/Workspace.hpp"
#include "Core/Dump/NameDump.hpp"
#include "Core/Dump/ObjectDump.hpp"
#include "Core/Dump/VTableDump.hpp"
#include "Core/Export/IdaMappingGenerator.hpp"
#include "Core/Dump/StructDefinitionsDump.hpp"
#include "Core/Export/DumpspaceGenerator.hpp"
#include "Core/System/MemoryProvider.hpp"
#include "Script/DecryptionScript.hpp"
#include "Apps/Desktop/Settings.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/Windows/EditorWindow.hpp"
#include "Apps/Desktop/Windows/HelloWindow.hpp"
#include "Apps/Desktop/Windows/LiveWindow.hpp"
#include "Apps/Desktop/Windows/LogWindow.hpp"
#include "Apps/Desktop/Windows/Palette.hpp"

#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/StringUtilities.h>

namespace
{
	Rml::String openMenu;
	std::vector<Rml::String> undefinedTypes;
	Rml::String memoryProviderDraft;

	void CopyUndefinedTypes()
	{
		std::string names;

		for (const auto& name : undefinedTypes)
		{
			if (!names.empty())
				names += '\n';

			names += name;
		}

		State::CopyText(names, "Copied " + std::to_string(undefinedTypes.size()) + " names");
	}

	void RunExport(const Rml::String& title, Session::JobWork work, const Rml::String& toastMessage)
	{
		if (!Session::HasDump())
		{
			State::ShowToast("Dump a game or load a project first");
			return;
		}

		State::RunProcessing(title, std::move(work), [toastMessage] { State::ShowToast(toastMessage); });
	}

	void GenerateDumpspace()
	{
		RunExport("Generating Dumpspace files", [](DumpProgress& progress, std::string& error)
		{
			const auto decryptionScriptPath = DecryptionScript::ResolvePath(Session::Config().decryptionScript, Session::ConfigDirectory());

			if (DumpspaceGenerator::Generate(Session::Database(), Session::Config(), Session::ProjectDirectory(), decryptionScriptPath, progress))
				return true;

			error = "Writing the Dumpspace files failed. The log has the details.";
			return false;
		}, "Dumpspace files written to " + (Session::ProjectDirectory() / "Dumpspace").string());
	}

	void GenerateNames()
	{
		RunExport("Generating FName dump", [](DumpProgress& progress, std::string& error)
		{
			if (NameDump::Generate(Session::Names(), Session::ProjectDirectory(), progress))
				return true;

			error = "Writing FNames.txt failed.";
			return false;
		}, "FNames.txt written to " + Session::ProjectDirectory().string());
	}

	void GenerateObjects()
	{
		RunExport("Generating GObjects dump", [](DumpProgress& progress, std::string& error)
		{
			auto* engine = Session::GetEngine();

			if (!engine)
			{
				error = "The GObjects dump needs the game attached and dumped.";
				return false;
			}

			if (ObjectDump::Generate(*engine, Session::ProjectDirectory(), progress))
				return true;

			error = "Writing GObjects.txt failed. The log has the details.";
			return false;
		}, "GObjects.txt written to " + Session::ProjectDirectory().string());
	}

	void GenerateVTables()
	{
		RunExport("Generating vtable dump", [](DumpProgress& progress, std::string& error)
		{
			auto* engine = Session::GetEngine();

			if (!engine)
			{
				error = "The vtable dump needs the game attached and dumped.";
				return false;
			}

			if (VTableDump::Generate(*engine, Session::ProjectDirectory(), progress))
				return true;

			error = "Writing VTables.txt failed. The log has the details.";
			return false;
		}, "VTables.txt written to " + Session::ProjectDirectory().string());
	}

	void GenerateIdaMappings()
	{
		RunExport("Generating IDA mappings", [](DumpProgress& progress, std::string& error)
		{
			if (IdaMappingGenerator::Generate(Session::Database(), Session::Config(), Session::GetEngine(), Session::ProjectDirectory(), progress))
				return true;

			error = "Writing the IDA mappings failed. The log has the details.";
			return false;
		}, "IDA mappings written to " + IdaMappingGenerator::OutputPath(Session::ProjectDirectory()).string());
	}

	void SaveProject()
	{
		const auto path = Session::ProjectDirectory() / (State::projectName + ".uedproj");

		RunExport("Saving project", [path](DumpProgress& progress, std::string& error) { return Session::SaveProject(path, progress, error); }, "Saved " + path.filename().string());
	}

	void SaveStructDefinitions()
	{
		if (!Session::HasDump())
			return;

		if (!StructDefinitionsDump::Generate(Session::Database(), Session::ProjectDirectory()))
		{
			State::ShowToast("Couldn't write StructDefinitions.txt");
			return;
		}

		State::ShowToast("Wrote StructDefinitions.txt");
	}

	void OpenEngineConfig()
	{
		if (!State::process && Session::GetConfigSource() == Session::ConfigSource::None)
		{
			State::ShowToast("Attach to the game first");
			return;
		}

		EngineConfigDialog::Open();
	}

	void CopyPackageNames()
	{
		std::string names;

		for (const auto& packageEntry : Workspace::Packages())
		{
			if (!names.empty())
				names += '\n';

			names += packageEntry.name;
		}

		State::CopyText(names, "Copied " + Workspace::FormatCount(Workspace::Packages().size()) + " package names");
		Logger::Log(LogLevel::Info, "PACKAGE", "Copied Package names to clipboard!");
	}

	void RequestLiveEditor()
	{
		if (!Session::GetEngine())
		{
			State::ShowToast("The live editor needs an attached game, this project was loaded offline");
			return;
		}

		State::OpenDialog("live-launch");
	}

	void StartLiveEditor()
	{
		State::CloseDialog();

		if (!LiveWindow::Start())
			return;

		Logger::Log(LogLevel::Info, "LIVE", "Live editor started");

		State::SetScreen("live");
	}

	void ExitLiveEditor()
	{
		State::CloseDialog();

		LiveWindow::Stop();

		Logger::Log(LogLevel::Info, "LIVE", "Live editor stopped");

		State::SetScreen("editor");
	}

	void CloseProject()
	{
		if (Session::IsBusy() || EngineConfigDialog::IsFinding())
		{
			State::ShowToast("Wait for the running task to finish");
			return;
		}

		if (Automation::RefuseWhileToolRuns())
			return;

		Session::CloseProject();
		Workspace::Clear();
		EditorWindow::Reset();
		HelloWindow::Reset();

		State::process.reset();
		State::projectName.clear();
		State::projectCreated = false;
		State::offline = false;

		Logger::Log(LogLevel::Info, "PROJECT", "Closed the project and detached from the game");

		State::SetScreen("start");
		State::Model().DirtyAllVariables();
	}

	void ApplyMemoryProvider(Rml::DataModelHandle model, Rml::Event&, const Rml::VariantList&)
	{
		const auto endpoint = Rml::StringUtilities::StripWhitespace(memoryProviderDraft);

		if (!MemoryProvider::Configure(endpoint))
		{
			State::ShowToast("Use host:port, such as 127.0.0.1:7878");
			return;
		}

		Settings::memoryProvider = endpoint;
		memoryProviderDraft = endpoint;
		Settings::Save();

		State::ShowToast(endpoint.empty() ? "Memory access uses the operating system" : "Memory access uses " + endpoint);

		model.DirtyVariable("memory_provider_draft");
		model.DirtyVariable("memory_provider_status");
	}

	void RunMenuAction(const Rml::String& action)
	{
		if (action == "load_project")
			ProjectPicker::Open();
		else if (action == "save_project")
			SaveProject();
		else if (action == "close_project")
			CloseProject();
		else if (action == "generate")
			GenerateDialog::Open();
		else if (action == "generate_dumpspace")
			GenerateDumpspace();
		else if (action == "upload_dumpspace")
			DumpspaceAccess::Require(DumpspaceAccess::Feature::Uploads, &DumpspaceUploadDialog::Open);
		else if (action == "generate_fnames")
			GenerateNames();
		else if (action == "generate_gobjects")
			GenerateObjects();
		else if (action == "generate_vtables")
			GenerateVTables();
		else if (action == "generate_ida_mappings")
			GenerateIdaMappings();
		else if (action == "engine_config")
			OpenEngineConfig();
		else if (action == "export_log")
			LogWindow::ExportLog();
		else if (action == "undefined_structs")
		{
			Logger::Log(LogLevel::Info, "PACKAGEWINDOW", "Getting undefined structs...");
			Logger::Log(LogLevel::Info, "PACKAGEWINDOW", "Done!");
			undefinedTypes = Session::Database().UnknownTypes();

			State::Dirty("undefined_types");
			State::OpenDialog("undefined");
		}
		else if (action == "copy_undefined")
			CopyUndefinedTypes();
		else if (action == "copy_package_names")
			CopyPackageNames();
		else if (action == "save_changes")
			SaveStructDefinitions();
		else if (action == "toggle_guess_class")
			LiveWindow::ToggleGuessClass();
		else if (action == "clear_superclass_cache")
			LiveWindow::ClearClassCache();
		else if (action == "request_live")
			RequestLiveEditor();
		else if (action == "request_exit_live")
			State::OpenDialog("live-quit");
		else if (action == "confirm_live")
			StartLiveEditor();
		else if (action == "confirm_exit_live")
			ExitLiveEditor();
		else if (action == "follow")
			State::ShowToast("Opens twitter.com/Spuckwaffel");
		else if (action == "open_settings")
		{
			memoryProviderDraft = Settings::memoryProvider;
			State::Dirty("memory_provider_draft");
			State::OpenDialog("settings");
		}
		else if (action == "open_palette")
			Palette::Open();
	}

	void MenuAction(Rml::DataModelHandle model, Rml::Event&, const Rml::VariantList& arguments)
	{
		if (arguments.empty())
			return;

		const auto action = arguments[0].Get<Rml::String>();

		if (action != "toggle_guess_class")
			MenuBar::CloseMenu(model);

		RunMenuAction(action);
	}
}

void MenuBar::Bind(Rml::DataModelConstructor& constructor)
{
	constructor.Bind("open_menu", &openMenu);
	constructor.Bind("light_theme", &Settings::lightTheme);
	constructor.Bind("memory_provider_draft", &memoryProviderDraft);
	constructor.Bind("export_size_asserts", &Settings::exportOptions.sizeAsserts);
	constructor.Bind("export_offset_asserts", &Settings::exportOptions.offsetAsserts);
	constructor.Bind("export_type_comments", &Settings::exportOptions.typeComments);
	constructor.Bind("export_offset_comments", &Settings::exportOptions.offsetComments);
	constructor.Bind("export_function_comments", &Settings::exportOptions.functionComments);

	constructor.BindFunc("memory_provider_status", [](Rml::Variant& value) { value = Settings::memoryProvider.empty() ? Rml::String("Using the operating system") : "Using " + Settings::memoryProvider; });

	constructor.BindEventCallback("apply_memory_provider", &ApplyMemoryProvider);

	constructor.Bind("undefined_types", &undefinedTypes);

	constructor.BindEventCallback("menu_action", &MenuAction);
}

void MenuBar::CloseMenu(Rml::DataModelHandle model)
{
	if (openMenu.empty())
		return;

	openMenu.clear();
	model.DirtyVariable("open_menu");
}
