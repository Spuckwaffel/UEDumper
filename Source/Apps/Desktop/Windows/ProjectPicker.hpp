#pragma once

#include <RmlUi/Core/DataModelHandle.h>

#include <filesystem>

namespace ProjectPicker
{
	void Bind(Rml::DataModelConstructor& constructor);

	void Open();

	void Load(const std::filesystem::path& path);
}
