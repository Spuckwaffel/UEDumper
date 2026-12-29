#pragma once

#include <RmlUi/Core/DataModelHandle.h>

#include <functional>

namespace DumpspaceAccess
{
	enum class Feature
	{
		Uploads,
		ConfigDownloads
	};

	void Bind(Rml::DataModelConstructor& constructor);

	void Require(Feature feature, std::function<void()> whenAllowed);
}
