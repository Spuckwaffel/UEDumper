#include "Apps/Desktop/State.hpp"

#include "Core/Base/Logger.hpp"
#include "Apps/Desktop/Platform/Window.hpp"
#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/Workspace.hpp"

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/SystemInterface.h>

#include <chrono>
#include <format>

namespace
{
	using Clock = std::chrono::steady_clock;

	constexpr auto toastDuration = std::chrono::milliseconds(1600);

	Rml::DataModelHandle modelHandle;

	Rml::String dumperVersion = "Version " UEDUMPER_VERSION;
	Rml::String rmluiVersion;

	Rml::String toastText;
	bool toastVisible = false;
	Clock::time_point toastHideTime;

	Rml::String processingTitle;
	Rml::String processingWidth = "0%";

	Rml::String EngineVersionText()
	{
		if (Session::GetConfigSource() == Session::ConfigSource::None)
			return "No engine config";

		const auto& config = Session::Config();

		return config.versionFound || !config.autoVersion ? "Unreal Engine " + config.VersionName() : std::string("Unreal Engine, version unknown");
	}

	Rml::String EngineShortName()
	{
		if (Session::GetConfigSource() == Session::ConfigSource::None)
			return {};

		const auto& config = Session::Config();

		return config.versionFound || !config.autoVersion ? "UE " + config.VersionName() : std::string("UE");
	}

	void UpdateToast()
	{
		if (!toastVisible || Clock::now() < toastHideTime)
			return;

		toastVisible = false;
		modelHandle.DirtyVariable("toast_visible");
	}

	void UpdateProcessing()
	{
		if (State::dialog != "processing")
			return;

		const auto& progress = Session::Progress();
		const int64_t total = progress.total;
		const int64_t done = progress.done;
		const int percent = total > 0 ? static_cast<int>(std::min<int64_t>(100, done * 100 / total)) : 0;

		auto width = std::format("{}%", percent);

		if (width == processingWidth)
			return;

		processingWidth = std::move(width);
		modelHandle.DirtyVariable("processing_width");
	}
}

void State::Bind(Rml::DataModelConstructor& constructor)
{
	rmluiVersion = Rml::GetVersion();

	constructor.Bind("screen", &screen);
	constructor.Bind("offline", &offline);
	constructor.Bind("dialog", &dialog);
	constructor.Bind("project_name", &projectName);
	constructor.Bind("project_created", &projectCreated);
	constructor.BindFunc("process_found", [](Rml::Variant& value) { value = process.has_value(); });

	constructor.Bind("dumper_version", &dumperVersion);
	constructor.Bind("rmlui_version", &rmluiVersion);

	constructor.Bind("toast_text", &toastText);
	constructor.Bind("toast_visible", &toastVisible);
	constructor.Bind("processing_title", &processingTitle);
	constructor.Bind("processing_width", &processingWidth);

	constructor.BindFunc("has_packages", [](Rml::Variant& value) { value = HasPackages(); });
	constructor.BindFunc("has_engine", [](Rml::Variant& value) { value = Session::GetEngine() != nullptr; });
	constructor.BindFunc("engine_version", [](Rml::Variant& value) { value = EngineVersionText(); });
	constructor.BindFunc("engine_short", [](Rml::Variant& value) { value = EngineShortName(); });
	constructor.BindFunc("process_name", [](Rml::Variant& value) { value = process ? process->Name() : Rml::String(); });
	constructor.BindFunc("base_address", [](Rml::Variant& value) { value = process ? Workspace::Hex(process->MainModule().baseAddress, 12) : Rml::String(); });

	constructor.BindFunc("process_id_text", [](Rml::Variant& value) { value = process ? Workspace::Hex(process->Id(), 5) : Rml::String(); });

	constructor.BindFunc("status_text", [](Rml::Variant& value)
	{
		if (screen == "dumping")
			value = Rml::String("Dumping");
		else if (screen == "live")
			value = Rml::String("Live");
		else if (offline)
			value = Rml::String("Offline");
		else if (process || HasPackages())
			value = Rml::String("Attached");
		else
			value = Rml::String("No process");
	});

	constructor.BindFunc("status_state", [](Rml::Variant& value)
	{
		if (screen == "dumping")
			value = Rml::String("busy");
		else if (screen == "live")
			value = Rml::String("live");
		else if (!offline && (process || HasPackages()))
			value = Rml::String("attached");
		else
			value = Rml::String("idle");
	});

	constructor.BindFunc("project_folder", [](Rml::Variant& value) { value = ProjectFolder(); });

	constructor.BindEventCallback("copy_text", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
	{
		if (arguments.size() < 2)
			return;

		CopyText(arguments[0].Get<Rml::String>(), arguments[1].Get<Rml::String>());
	});

	constructor.BindEventCallback("close_dialog", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&)
	{
		if (dialog != "processing")
			CloseDialog();
	});
}

void State::SetModel(const Rml::DataModelHandle model)
{
	modelHandle = model;
}

Rml::DataModelHandle State::Model()
{
	return modelHandle;
}

void State::Update()
{
	UpdateToast();

	UpdateProcessing();
}

void State::Dirty(const Rml::String& variableName)
{
	modelHandle.DirtyVariable(variableName);
}

void State::SetScreen(const Rml::String& screenName)
{
	screen = screenName;

	modelHandle.DirtyAllVariables();
}

void State::OpenDialog(const Rml::String& dialogName)
{
	dialog = dialogName;

	modelHandle.DirtyVariable("dialog");
}

void State::CloseDialog()
{
	dialog.clear();

	modelHandle.DirtyVariable("dialog");
}

bool State::HasPackages()
{
	return screen == "editor" || screen == "live";
}

std::string State::ProjectFolder()
{
	return DisplayPath(Session::ProjectDirectory());
}

std::string State::DisplayPath(const std::filesystem::path& path)
{
	const auto relative = path.lexically_relative(Window::GetBaseDirectory());

	if (relative.empty() || *relative.begin() == "..")
		return path.string();

	return relative.string();
}

void State::ShowToast(const Rml::String& message)
{
	toastText = message;
	toastVisible = true;
	toastHideTime = Clock::now() + toastDuration;

	modelHandle.DirtyVariable("toast_text");
	modelHandle.DirtyVariable("toast_visible");
}

void State::CopyText(const Rml::String& text, const Rml::String& toastMessage)
{
	Rml::GetSystemInterface()->SetClipboardText(text);

	ShowToast(toastMessage);
}

void State::RunProcessing(const Rml::String& title, Session::JobWork work, std::function<void()> onSuccess)
{
	processingTitle = title;
	processingWidth = "0%";

	modelHandle.DirtyVariable("processing_title");
	modelHandle.DirtyVariable("processing_width");

	OpenDialog("processing");

	Session::RunJob(std::move(work), [title, onSuccess = std::move(onSuccess)](const bool succeeded, const std::string& error)
	{
		CloseDialog();

		if (!succeeded)
		{
			Logger::Log(LogLevel::Error, "MAIN", "%s failed: %s", title.c_str(), error.c_str());
			ShowToast(error);
			return;
		}

		if (onSuccess)
			onSuccess();
	});
}
