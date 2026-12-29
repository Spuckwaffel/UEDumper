#pragma once

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Event.h>

namespace LogWindow
{
	void Bind(Rml::DataModelConstructor& constructor);

	void ExportLog();

	void Update(Rml::DataModelHandle model);

	void ResizeDock(Rml::DataModelHandle model, float mouseY);

	[[nodiscard]] bool HandleKey(Rml::Event& event);
}
