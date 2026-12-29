#include "Core/Base/Logger.hpp"
#include "Apps/Desktop/Automation.hpp"
#include "Apps/Desktop/Interface.hpp"
#include "Apps/Desktop/Platform/Window.hpp"
#include "Apps/Desktop/Settings.hpp"
#include "Core/System/MemoryProvider.hpp"

#include <SDL3/SDL_main.h>

int main(int, char**)
{
	Logger::Log(LogLevel::Info, "MAIN", "Starting UEDumper %s", UEDUMPER_VERSION);

	if (!Window::Create("UEDumper", 1280, 800))
		return 1;

	Settings::Load(Window::GetBaseDirectory() / "UEDumper.toml");
	Logger::SetLogLevel(Settings::showAllLogLevels ? LogLevel::All : LogLevel::Normal);
	MemoryProvider::Configure(Settings::memoryProvider);

	if (!Interface::Initialize())
	{
		Interface::Shutdown();
		Window::Shutdown();
		return 1;
	}

	Automation::Initialize();

	bool running = true;

	while (running)
	{
		running = Window::ProcessEvents(Interface::GetContext());

		Interface::Update();

		Window::BeginFrame();
		Interface::Render();
		Window::PresentFrame();
	}

	Window::Hide();

	Automation::Shutdown();
	Interface::Shutdown();
	Window::Shutdown();

	return 0;
}
