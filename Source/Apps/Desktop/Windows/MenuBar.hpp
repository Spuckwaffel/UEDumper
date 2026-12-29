#pragma once

#include <RmlUi/Core/DataModelHandle.h>

namespace MenuBar
{
	void Bind(Rml::DataModelConstructor& constructor);

	void CloseMenu(Rml::DataModelHandle model);
}
