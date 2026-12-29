#pragma once

#include <RmlUi/Core/Types.h>

#include <filesystem>
#include <functional>
#include <string>

namespace Rml
{
	class Context;
	class RenderInterface;
	class SystemInterface;
}

namespace Window
{
	bool Create(const char* title, int width, int height);

	void Hide();

	void Shutdown();

	Rml::SystemInterface* GetSystemInterface();

	Rml::RenderInterface* GetRenderInterface();

	Rml::Vector2i GetSize();

	float GetDisplayScale();

	std::filesystem::path GetBaseDirectory();

	void Wake();

	void ShowOpenFileDialog(const std::string& filterName, const std::string& filterPattern, std::function<void(const std::filesystem::path&)> onChosen);

	void OpenUrl(const std::string& url);

	bool ProcessEvents(Rml::Context* context);

	void BeginFrame();

	void PresentFrame();
}
