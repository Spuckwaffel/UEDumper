#pragma once

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Types.h>

namespace LiveWindow
{
	void Bind(Rml::DataModelConstructor& constructor);

	void Update(Rml::DataModelHandle model);

	bool Start();

	void Stop();

	void ToggleGuessClass();

	void ClearClassCache();

	void ResizeColumn(Rml::DataModelHandle model, const Rml::String& handleId, float mouseX);
}
