#pragma once

#include <RmlUi/Core/DataModelHandle.h>

#include <cstdint>

namespace HelloWindow
{
	void Bind(Rml::DataModelConstructor& constructor);

	void Update(Rml::DataModelHandle model);

	void AttachProcess(uint32_t processId);

	void Reset();
}
