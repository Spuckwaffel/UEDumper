#include "Apps/Desktop/Interface.hpp"

#include "Core/Base/Logger.hpp"
#include "Apps/Desktop/Automation.hpp"
#include "Apps/Desktop/Platform/Window.hpp"
#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/Workspace.hpp"
#include "Apps/Desktop/Settings.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/UiFiles.hpp"
#include "Apps/Desktop/Windows/DumpWindow.hpp"
#include "Apps/Desktop/Windows/DumpspaceAccess.hpp"
#include "Apps/Desktop/Windows/DumpspaceConfigDialog.hpp"
#include "Apps/Desktop/Windows/DumpspaceUploadDialog.hpp"
#include "Apps/Desktop/Windows/EngineConfigDialog.hpp"
#include "Apps/Desktop/Windows/GenerateDialog.hpp"
#include "Apps/Desktop/Windows/EditorWindow.hpp"
#include "Apps/Desktop/Windows/HelloWindow.hpp"
#include "Apps/Desktop/Windows/LiveWindow.hpp"
#include "Apps/Desktop/Windows/LogWindow.hpp"
#include "Apps/Desktop/Windows/MenuBar.hpp"
#include "Apps/Desktop/Windows/Palette.hpp"
#include "Apps/Desktop/Windows/ProcessPicker.hpp"
#include "Apps/Desktop/Windows/ProjectPicker.hpp"
#include "Apps/Desktop/Windows/ScriptWindow.hpp"

#include <RmlUi/Core.h>
#include <RmlUi/Debugger.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <unordered_map>

namespace
{
	constexpr int maximumIncludeDepth = 8;

	bool initialised = false;

	bool debuggerInitialised = false;

	Rml::Context* context = nullptr;
	Rml::ElementDocument* document = nullptr;
	Rml::DataModelHandle model;
	Rml::String focusedDialog;

	class DocumentListener final : public Rml::EventListener
	{
	public:
		void ProcessEvent(Rml::Event& event) override
		{
			switch (event.GetId())
			{
			case Rml::EventId::Click:
				if (!event.GetTargetElement()->Closest(".menu"))
					MenuBar::CloseMenu(model);

				if (!event.GetTargetElement()->Closest(".context-menu"))
					EditorWindow::ClosePackageMenu();

				break;

			case Rml::EventId::Keydown: HandleKey(event); break;

			case Rml::EventId::Drag:
				if (event.GetTargetElement()->GetId() == "dock-resize")
					LogWindow::ResizeDock(model, event.GetParameter<float>("mouse_y", 0.0f));
				else if (event.GetTargetElement()->IsClassSet("column-resize"))
					LiveWindow::ResizeColumn(model, event.GetTargetElement()->GetId(), event.GetParameter<float>("mouse_x", 0.0f));

				break;

			default: break;
			}
		}

	private:
		static void HandleKey(Rml::Event& event)
		{
			const auto key = static_cast<Rml::Input::KeyIdentifier>(event.GetParameter<int>("key_identifier", 0));
			const bool controlDown = event.GetParameter<int>("ctrl_key", 0) != 0;
			const bool altDown = event.GetParameter<int>("alt_key", 0) != 0;

			if (key == Rml::Input::KI_F8)
			{
				if (!debuggerInitialised)
					debuggerInitialised = Rml::Debugger::Initialise(context);

				Rml::Debugger::SetVisible(!Rml::Debugger::IsVisible());
				return;
			}

			if (controlDown && key == Rml::Input::KI_K)
			{
				Palette::Open();
				return;
			}

			if (altDown && (key == Rml::Input::KI_LEFT || key == Rml::Input::KI_RIGHT))
			{
				if (State::dialog.empty())
					EditorWindow::StepHistory(key == Rml::Input::KI_LEFT ? -1 : 1);

				return;
			}

			if (Palette::HandleKey(key))
			{
				event.StopPropagation();
				return;
			}

			if (ScriptWindow::HandleKey(event))
			{
				event.StopPropagation();
				return;
			}

			if (LogWindow::HandleKey(event))
			{
				event.StopPropagation();
				return;
			}

			if (key != Rml::Input::KI_ESCAPE)
				return;

			if (EditorWindow::ClosePackageMenu())
				return;

			if (!State::dialog.empty())
			{
				if (State::dialog != "processing")
					State::CloseDialog();

				return;
			}

			MenuBar::CloseMenu(model);
		}
	};

	DocumentListener documentListener;

	class EmbeddedFileInterface final : public Rml::FileInterface
	{
	public:
		Rml::FileHandle Open(const Rml::String& path) override
		{
			const auto* file = UiFiles::Find(path);
			if (!file)
				return {};

			const auto handle = nextHandle++;
			openFiles.emplace(handle, OpenFile{ file->contents, 0 });

			return handle;
		}

		void Close(const Rml::FileHandle handle) override { openFiles.erase(handle); }

		size_t Read(void* buffer, const size_t size, const Rml::FileHandle handle) override
		{
			auto& openFile = openFiles.at(handle);
			const size_t readSize = std::min(size, openFile.contents.size() - openFile.position);

			std::memcpy(buffer, openFile.contents.data() + openFile.position, readSize);
			openFile.position += readSize;

			return readSize;
		}

		bool Seek(const Rml::FileHandle handle, const long offset, const int origin) override
		{
			auto& openFile = openFiles.at(handle);

			const auto base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? static_cast<long>(openFile.position) : static_cast<long>(openFile.contents.size());
			const auto position = base + offset;

			if (position < 0 || position > static_cast<long>(openFile.contents.size()))
				return false;

			openFile.position = static_cast<size_t>(position);
			return true;
		}

		size_t Tell(const Rml::FileHandle handle) override { return openFiles.at(handle).position; }

		size_t Length(const Rml::FileHandle handle) override { return openFiles.at(handle).contents.size(); }

	private:
		struct OpenFile
		{
			std::string_view contents;
			size_t position = 0;
		};

		std::unordered_map<Rml::FileHandle, OpenFile> openFiles;
		Rml::FileHandle nextHandle = 1;
	};

	EmbeddedFileInterface fileInterface;

	bool LoadFonts()
	{
		int loadedCount = 0;

		for (const auto& file : UiFiles::Files())
		{
			if (!file.path.starts_with("Fonts/") || !file.path.ends_with(".ttf"))
				continue;

			const bool isFallback = file.path == "Fonts/Inter-Regular.ttf";
			const Rml::String path(file.path);

			if (Rml::LoadFontFace(path, isFallback))
				loadedCount++;
			else
				Logger::Log(LogLevel::Warning, "INTERFACE", "Could not load font %s", path.c_str());
		}

		return loadedCount > 0;
	}

	std::optional<std::string> ReadMarkup(const std::filesystem::path& path, const int depth)
	{
		constexpr std::string_view includeOpen = "<include src=\"";
		constexpr std::string_view includeClose = "\"/>";

		const auto* file = UiFiles::Find(path.lexically_normal().generic_string());
		if (!file || depth > maximumIncludeDepth)
		{
			Logger::Log(LogLevel::Error, "INTERFACE", "Could not read %s", path.generic_string().c_str());
			return std::nullopt;
		}

		std::string markup(file->contents);
		size_t position = markup.find(includeOpen);

		while (position != std::string::npos)
		{
			const size_t sourceStart = position + includeOpen.size();
			const size_t sourceEnd = markup.find(includeClose, sourceStart);

			if (sourceEnd == std::string::npos)
				break;

			const auto includedMarkup = ReadMarkup(path.parent_path() / markup.substr(sourceStart, sourceEnd - sourceStart), depth + 1);
			if (!includedMarkup)
				return std::nullopt;

			markup.replace(position, sourceEnd + includeClose.size() - position, *includedMarkup);
			position = markup.find(includeOpen, position + includedMarkup->size());
		}

		return markup;
	}

	void RegisterSharedTypes(Rml::DataModelConstructor& constructor)
	{
		if (auto tokenHandle = constructor.RegisterStruct<Workspace::TypeToken>())
		{
			tokenHandle.RegisterMember("text", &Workspace::TypeToken::text);
			tokenHandle.RegisterMember("style", &Workspace::TypeToken::style);
		}

		constructor.RegisterArray<std::vector<Workspace::TypeToken>>();
		constructor.RegisterArray<std::vector<Rml::String>>();
	}

	bool CreateDataModel()
	{
		Rml::DataModelConstructor constructor = context->CreateDataModel("app");
		if (!constructor)
			return false;

		RegisterSharedTypes(constructor);

		State::Bind(constructor);
		MenuBar::Bind(constructor);
		HelloWindow::Bind(constructor);
		DumpWindow::Bind(constructor);
		EngineConfigDialog::Bind(constructor);
		GenerateDialog::Bind(constructor);
		ProjectPicker::Bind(constructor);
		EditorWindow::Bind(constructor);
		LiveWindow::Bind(constructor);
		Palette::Bind(constructor);
		ProcessPicker::Bind(constructor);
		DumpspaceAccess::Bind(constructor);
		DumpspaceConfigDialog::Bind(constructor);
		DumpspaceUploadDialog::Bind(constructor);
		LogWindow::Bind(constructor);
		Automation::Bind(constructor);
		ScriptWindow::Bind(constructor);

		model = constructor.GetModelHandle();
		State::SetModel(model);
		return true;
	}

	void FocusDialogInput()
	{
		if (State::dialog == focusedDialog)
			return;

		focusedDialog = State::dialog;

		Rml::ElementList candidates;
		document->QuerySelectorAll(candidates, ".layer [autofocus]");

		for (auto* candidate : candidates)
		{
			if (!candidate->IsVisible(true))
				continue;

			candidate->Focus();
			return;
		}
	}
}

bool Interface::Initialize()
{
	Rml::SetSystemInterface(Window::GetSystemInterface());
	Rml::SetFileInterface(&fileInterface);
	Rml::SetRenderInterface(Window::GetRenderInterface());

	if (!Rml::Initialise())
	{
		Logger::Log(LogLevel::Error, "INTERFACE", "Could not initialise RmlUi");
		return false;
	}

	initialised = true;

	context = Rml::CreateContext("main", Window::GetSize());
	if (!context)
	{
		Logger::Log(LogLevel::Error, "INTERFACE", "Could not create the RmlUi context");
		return false;
	}

	context->SetDensityIndependentPixelRatio(Window::GetDisplayScale());

	if (!LoadFonts())
	{
		Logger::Log(LogLevel::Error, "INTERFACE", "No fonts are embedded");
		return false;
	}

	if (!CreateDataModel())
	{
		Logger::Log(LogLevel::Error, "INTERFACE", "Could not create the data model");
		return false;
	}

	const std::filesystem::path documentPath = "Documents/Main.rml";
	const auto markup = ReadMarkup(documentPath, 0);

	if (markup)
		document = context->LoadDocumentFromMemory(*markup, documentPath.generic_string());

	if (!document)
	{
		Logger::Log(LogLevel::Error, "INTERFACE", "Could not load %s", documentPath.generic_string().c_str());
		return false;
	}

	document->AddEventListener(Rml::EventId::Click, &documentListener);
	document->AddEventListener(Rml::EventId::Keydown, &documentListener, true);
	document->AddEventListener(Rml::EventId::Drag, &documentListener);

	document->Show();

	Logger::Log(LogLevel::Info, "INTERFACE", "Loaded the interface with RmlUi %s", Rml::GetVersion().c_str());
	return true;
}

void Interface::Update()
{
	Session::Update();

	State::Update();

	HelloWindow::Update(model);
	DumpWindow::Update();
	EditorWindow::Update(model);
	LiveWindow::Update(model);
	Palette::Update(model);
	ProcessPicker::Update(model);
	DumpspaceConfigDialog::Update(model);
	DumpspaceUploadDialog::Update(model);
	EngineConfigDialog::Update();
	LogWindow::Update(model);
	Automation::Update(model);
	ScriptWindow::Update();

	const bool settingsChanged = model.IsVariableDirty("light_theme") || model.IsVariableDirty("log_show_all") || model.IsVariableDirty("mcp_enabled") || model.IsVariableDirty("mcp_port") || model.IsVariableDirty("export_size_asserts") ||
								 model.IsVariableDirty("export_offset_asserts") || model.IsVariableDirty("export_type_comments") || model.IsVariableDirty("export_offset_comments") || model.IsVariableDirty("export_function_comments");

	if (settingsChanged)
		Settings::Save();

	context->Update();

	FocusDialogInput();
}

void Interface::Render()
{
	context->Render();
}

void Interface::Shutdown()
{
	Session::Shutdown();

	if (document)
	{
		document->RemoveEventListener(Rml::EventId::Click, &documentListener);
		document->RemoveEventListener(Rml::EventId::Keydown, &documentListener, true);
		document->RemoveEventListener(Rml::EventId::Drag, &documentListener);
	}

	if (initialised)
		Rml::Shutdown();

	initialised = false;
	debuggerInitialised = false;

	context = nullptr;
	document = nullptr;
}

Rml::Context* Interface::GetContext()
{
	return context;
}

Rml::ElementDocument* Interface::GetDocument()
{
	return document;
}
