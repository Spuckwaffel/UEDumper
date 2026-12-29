#pragma once

#include "Apps/Desktop/Session.hpp"
#include "Core/System/Process.hpp"

#include <RmlUi/Core/DataModelHandle.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace State
{
	inline Rml::String screen = "start";
	inline bool offline = false;
	inline Rml::String dialog;
	inline Rml::String projectName;
	inline bool projectCreated = false;
	inline std::optional<Process> process;

	void Bind(Rml::DataModelConstructor& constructor);

	void SetModel(Rml::DataModelHandle model);

	Rml::DataModelHandle Model();

	void Update();

	void Dirty(const Rml::String& variableName);

	void SetScreen(const Rml::String& screenName);

	void OpenDialog(const Rml::String& dialogName);

	void CloseDialog();

	bool HasPackages();

	std::string ProjectFolder();

	std::string DisplayPath(const std::filesystem::path& path);

	void ShowToast(const Rml::String& message);

	void CopyText(const Rml::String& text, const Rml::String& toastMessage);

	void RunProcessing(const Rml::String& title, Session::JobWork work, std::function<void()> onSuccess = {});
}
