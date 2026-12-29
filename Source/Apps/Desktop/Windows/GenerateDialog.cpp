#include "Apps/Desktop/Windows/GenerateDialog.hpp"

#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/Settings.hpp"
#include "Apps/Desktop/State.hpp"
#include "Core/Export/FeatureFlags.hpp"
#include "Core/Export/Languages/LanguageGenerator.hpp"
#include "Core/Export/SdkGenerator.hpp"
#include "Script/Export/ExportTargets.hpp"

#include <RmlUi/Core/Event.h>

#include <format>

namespace
{
	const std::string sdkOutput = "sdk";
	const std::string internalSdkOutput = "internal_sdk";
	const std::string mdkOutput = "mdk";

	Language SelectedLanguage()
	{
		return Settings::generateOutput == internalSdkOutput ? Language::Cpp : Settings::generateLanguage;
	}

	std::filesystem::path OutputFolder()
	{
		if (Settings::generateOutput == internalSdkOutput)
			return Session::ProjectDirectory() / SdkGenerator::OutputFolderName(FeatureFlags::Sdk::ExperimentalInternal);

		return Session::ProjectDirectory() / Languages::FolderName(Settings::generateOutput == mdkOutput ? "MDK" : "SDK", SelectedLanguage());
	}

	Rml::String OutputDescription()
	{
		if (Settings::generateOutput == internalSdkOutput)
			return "A DLL project with functions you can call through ProcessEvent. Experimental, and only in C++.";

		if (Settings::generateOutput == mdkOutput)
			return "A project that attaches to the game and reads it from outside, with a test program.";

		return "Only the types: every class, struct and enum with its exact layout.";
	}

	Rml::String LanguageDescription()
	{
		if (Settings::generateOutput == internalSdkOutput)
			return "A CMake project. Needs CMake and a C++20 compiler.";

		const bool isMdk = Settings::generateOutput == mdkOutput;

		switch (SelectedLanguage())
		{
		case Language::Rust: return isMdk ? "A Cargo package without dependencies. Needs Rust 1.77 or newer." : "A Cargo library without dependencies. Needs Rust 1.77 or newer.";
		case Language::CSharp: return isMdk ? "Two .NET projects, a library and the test program. Needs the .NET 8 SDK or newer." : "A .NET class library. Needs the .NET 8 SDK or newer.";
		case Language::Lua: return isMdk ? "Lua files you can edit and run right away. Needs LuaJIT." : "Tables with offsets, sizes and enum values. Runs in Lua 5.1 or newer.";
		default: return isMdk ? "A CMake project. Needs CMake and a C++23 compiler." : "Headers to include in your own project.";
		}
	}

	void DirtyAll()
	{
		for (const auto* name : { "generate_output", "generate_language", "generate_output_text", "generate_language_text", "generate_folder", "generate_replaces" })
			State::Dirty(name);
	}

	bool Generate(const std::string& output, const Language language, DumpProgress& progress, std::string& error)
	{
		auto* engine = Session::GetEngine();
		const auto& config = engine ? engine->Config() : Session::Config();
		const auto directory = Session::ProjectDirectory();

		const auto report = [&error](const std::expected<void, std::string>& written)
		{
			if (!written)
				error = written.error();

			return written.has_value();
		};

		if (output == sdkOutput)
			return report(LanguageGenerator::GenerateSdk(Session::Database(), config, directory, language, Settings::exportOptions, progress));

		if (output == mdkOutput)
		{
			const auto testTarget = ExportTargets::Mdk(Session::Config(), engine ? &engine->GetProcess() : nullptr, Session::ConfigDirectory(), language);

			if (!testTarget)
			{
				error = testTarget.error();
				return false;
			}

			return report(LanguageGenerator::GenerateMdk(Session::Database(), Session::Config(), directory, language, *testTarget, Settings::exportOptions, progress));
		}

		const auto runtimeTarget = ExportTargets::InternalSdk(config, engine, Session::ConfigDirectory());

		if (!runtimeTarget)
		{
			error = runtimeTarget.error();
			return false;
		}

		if (SdkGenerator::Generate(Session::Database(), config, directory, FeatureFlags::Sdk::ExperimentalInternal, *runtimeTarget, Settings::exportOptions, progress))
			return true;

		error = "Writing the internal SDK failed. The log has the details.";
		return false;
	}

	void Start()
	{
		if (!Session::HasDump())
		{
			State::ShowToast("Dump a game or load a project first");
			return;
		}

		Settings::Save();

		const auto output = Settings::generateOutput;
		const auto language = SelectedLanguage();
		const std::string_view label = output == sdkOutput ? "SDK" : output == mdkOutput ? "MDK" : "internal SDK";
		const auto written = std::format("{} written to {}", output == internalSdkOutput ? "Internal SDK" : label, OutputFolder().string());

		State::RunProcessing(std::format("Generating {} in {}", label, Languages::Get(language).name), [output, language](DumpProgress& progress, std::string& error) { return Generate(output, language, progress, error); },
			[written] { State::ShowToast(written); });
	}

	void GenerateAction(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
	{
		if (arguments.empty())
			return;

		const auto action = arguments[0].Get<Rml::String>();

		if (action == "start")
		{
			Start();
			return;
		}

		if (arguments.size() < 2)
			return;

		const auto choice = arguments[1].Get<Rml::String>();

		if (action == "output")
			Settings::generateOutput = choice;
		else if (action == "language" && Settings::generateOutput != internalSdkOutput)
			Settings::generateLanguage = Languages::FromKey(choice).value_or(Language::Cpp);

		DirtyAll();
	}
}

void GenerateDialog::Bind(Rml::DataModelConstructor& constructor)
{
	constructor.Bind("generate_output", &Settings::generateOutput);

	constructor.BindFunc("generate_language", [](Rml::Variant& value) { value = Rml::String(Languages::Get(SelectedLanguage()).key); });
	constructor.BindFunc("generate_output_text", [](Rml::Variant& value) { value = OutputDescription(); });
	constructor.BindFunc("generate_language_text", [](Rml::Variant& value) { value = LanguageDescription(); });
	constructor.BindFunc("generate_folder", [](Rml::Variant& value) { value = State::ProjectFolder() + "/" + OutputFolder().filename().string(); });

	constructor.BindFunc("generate_replaces", [](Rml::Variant& value)
	{
		std::error_code errorCode;
		value = std::filesystem::exists(OutputFolder(), errorCode);
	});

	constructor.BindEventCallback("generate", &GenerateAction);
}

void GenerateDialog::Open()
{
	DirtyAll();
	State::OpenDialog("generate");
}
