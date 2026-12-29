#pragma once

#include <RmlUi/Core/DataModelHandle.h>

namespace DumpspaceUploadDialog
{
	void Bind(Rml::DataModelConstructor& constructor);

	void Open();

	void Update(Rml::DataModelHandle model);
}
