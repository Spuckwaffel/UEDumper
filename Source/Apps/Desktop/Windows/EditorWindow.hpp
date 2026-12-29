#pragma once

#include <RmlUi/Core/DataModelHandle.h>

#include <string>

namespace EditorWindow
{
	void Bind(Rml::DataModelConstructor& constructor);

	void Update(Rml::DataModelHandle model);

	void Reset();

	void OpenObject(const std::string& name);

	void StepHistory(int direction);

	bool ClosePackageMenu();
}
