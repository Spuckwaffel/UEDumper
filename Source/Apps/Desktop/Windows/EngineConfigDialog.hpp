#pragma once

#include <RmlUi/Core/DataModelHandle.h>

namespace EngineConfigDialog
{
	void Bind(Rml::DataModelConstructor& constructor);

	void Open();

	void Update();

	[[nodiscard]] bool IsFinding();
}
