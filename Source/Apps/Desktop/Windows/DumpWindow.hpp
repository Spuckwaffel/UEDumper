#pragma once

#include <RmlUi/Core/DataModelHandle.h>

namespace DumpWindow
{
	void Bind(Rml::DataModelConstructor& constructor);

	void Update();

	void Start();

	bool Continue(bool ignoreProblem);
}
