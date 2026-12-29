#pragma once

#include <RmlUi/Core/DataModelHandle.h>
#include <RmlUi/Core/Input.h>

namespace Palette
{
	void Bind(Rml::DataModelConstructor& constructor);

	void Update(Rml::DataModelHandle model);

	void Open();

	bool HandleKey(Rml::Input::KeyIdentifier key);
}
