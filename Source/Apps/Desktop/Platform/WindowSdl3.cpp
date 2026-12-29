#include "Apps/Desktop/Platform/Window.hpp"

#include "Core/Base/Logger.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/FileInterface.h>

#include <RmlUi_Platform_SDL.h>
#include <RmlUi_Renderer_GL3.h>

#define STB_IMAGE_IMPLEMENTATION
#include <stb/stb_image.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace
{
	class LoggingSystemInterface final : public SystemInterface_SDL
	{
	public:
		using SystemInterface_SDL::SystemInterface_SDL;

		bool LogMessage(const Rml::Log::Type type, const Rml::String& message) override
		{
			Logger::Log(LogLevelOf(type), "RMLUI", "%s", message.c_str());
			return true;
		}

	private:
		static LogLevel LogLevelOf(const Rml::Log::Type type)
		{
			switch (type)
			{
			case Rml::Log::LT_ERROR:
			case Rml::Log::LT_ASSERT: return LogLevel::Error;
			case Rml::Log::LT_WARNING: return LogLevel::Warning;
			default: return LogLevel::Debug;
			}
		}
	};

	class RenderInterface final : public RenderInterface_GL3
	{
	public:
		Rml::TextureHandle LoadTexture(Rml::Vector2i& textureDimensions, const Rml::String& source) override
		{
			auto* fileInterface = Rml::GetFileInterface();

			const auto fileHandle = fileInterface->Open(source);
			if (!fileHandle)
				return {};

			const size_t fileSize = fileInterface->Length(fileHandle);

			std::vector<unsigned char> fileBytes(fileSize);
			fileInterface->Read(fileBytes.data(), fileSize, fileHandle);
			fileInterface->Close(fileHandle);

			int width = 0;
			int height = 0;
			int channels = 0;

			auto* pixels = stbi_load_from_memory(fileBytes.data(), static_cast<int>(fileBytes.size()), &width, &height, &channels, 4);
			if (!pixels)
			{
				Logger::Log(LogLevel::Warning, "WINDOW", "Could not load image %s", source.c_str());
				return {};
			}

			const size_t byteCount = static_cast<size_t>(width) * height * 4;

			for (size_t pixel = 0; pixel < byteCount; pixel += 4)
			{
				const int alpha = pixels[pixel + 3];

				for (size_t channel = 0; channel < 3; channel++)
					pixels[pixel + channel] = static_cast<unsigned char>(pixels[pixel + channel] * alpha / 255);
			}

			textureDimensions = { width, height };

			const auto texture = GenerateTexture({ pixels, byteCount }, textureDimensions);

			stbi_image_free(pixels);
			return texture;
		}
	};

	struct WindowState
	{
		explicit WindowState(SDL_Window* window) : systemInterface(window), window(window) {}

		LoggingSystemInterface systemInterface;
		RenderInterface renderInterface;
		TextInputMethodEditor_SDL textInputEditor;

		SDL_Window* window = nullptr;
		SDL_GLContext glContext = nullptr;
	};

	std::unique_ptr<WindowState> state;

	struct FileDialogRequest
	{
		std::string filterName;
		std::string filterPattern;
		SDL_DialogFileFilter filter{};
		std::function<void(const std::filesystem::path&)> onChosen;
	};

	void SDLCALL OnFileDialogClosed(void* userdata, const char* const* fileList, int)
	{
		const std::unique_ptr<FileDialogRequest> request(static_cast<FileDialogRequest*>(userdata));

		if (!fileList)
		{
			Logger::Log(LogLevel::Error, "WINDOW", "The file dialog failed: %s", SDL_GetError());
			return;
		}

		if (!fileList[0])
			return;

		request->onChosen(std::filesystem::path(reinterpret_cast<const char8_t*>(fileList[0])));

		Window::Wake();
	}

	void DestroyWindow(SDL_Window* window, SDL_GLContext glContext)
	{
		if (glContext)
			SDL_GL_DestroyContext(glContext);

		if (window)
			SDL_DestroyWindow(window);

		SDL_Quit();
	}
}

bool Window::Create(const char* title, const int width, const int height)
{
#ifdef __linux__
	SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
#endif

	SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition");
	SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");

	SDL_SetAppMetadata("UEDumper", "2.0.0", "com.spuckwaffel.uedumper");

	if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
	{
		Logger::Log(LogLevel::Error, "WINDOW", "SDL_Init failed: %s", SDL_GetError());
		return false;
	}

	SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

	const float displayScale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
	const float windowScale = displayScale > 0.0f ? displayScale : 1.0f;

	constexpr SDL_WindowFlags windowFlags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN;

	SDL_Window* window = SDL_CreateWindow(title, static_cast<int>(width * windowScale), static_cast<int>(height * windowScale), windowFlags);
	if (!window)
	{
		Logger::Log(LogLevel::Error, "WINDOW", "SDL_CreateWindow failed: %s", SDL_GetError());
		DestroyWindow(nullptr, nullptr);
		return false;
	}

	SDL_GLContext glContext = SDL_GL_CreateContext(window);
	if (!glContext)
	{
		Logger::Log(LogLevel::Error, "WINDOW", "SDL_GL_CreateContext failed: %s", SDL_GetError());
		DestroyWindow(window, nullptr);
		return false;
	}

	SDL_GL_MakeCurrent(window, glContext);
	SDL_GL_SetSwapInterval(1);

	Rml::String glMessage;
	if (!RmlGL3::Initialize(&glMessage))
	{
		Logger::Log(LogLevel::Error, "WINDOW", "Could not load OpenGL: %s", glMessage.c_str());
		DestroyWindow(window, glContext);
		return false;
	}

	state = std::make_unique<WindowState>(window);
	state->glContext = glContext;

	if (!state->renderInterface)
	{
		Logger::Log(LogLevel::Error, "WINDOW", "Could not create the OpenGL 3 renderer");
		state.reset();
		RmlGL3::Shutdown();
		DestroyWindow(window, glContext);
		return false;
	}

	const auto size = GetSize();
	state->renderInterface.SetViewport(size.x, size.y);

	Rml::SetTextInputHandler(&state->textInputEditor);

	SDL_ShowWindow(window);

	Logger::Log(LogLevel::Info, "WINDOW", "Using SDL video driver %s, %s", SDL_GetCurrentVideoDriver(), glMessage.c_str());
	return true;
}

void Window::Hide()
{
	SDL_HideWindow(state->window);
}

void Window::Shutdown()
{
	if (!state)
		return;

	SDL_Window* window = state->window;
	SDL_GLContext glContext = state->glContext;

	state.reset();
	RmlGL3::Shutdown();
	DestroyWindow(window, glContext);
}

Rml::SystemInterface* Window::GetSystemInterface()
{
	return &state->systemInterface;
}

Rml::RenderInterface* Window::GetRenderInterface()
{
	return &state->renderInterface;
}

Rml::Vector2i Window::GetSize()
{
	int width = 0;
	int height = 0;
	SDL_GetWindowSizeInPixels(state->window, &width, &height);

	return { width, height };
}

float Window::GetDisplayScale()
{
	const float scale = SDL_GetWindowDisplayScale(state->window);

	return scale > 0.0f ? scale : 1.0f;
}

std::filesystem::path Window::GetBaseDirectory()
{
	const char* basePath = SDL_GetBasePath();

	return std::filesystem::path(basePath ? basePath : "");
}

void Window::Wake()
{
	SDL_Event event{};
	event.type = SDL_EVENT_USER;

	SDL_PushEvent(&event);
}

void Window::ShowOpenFileDialog(const std::string& filterName, const std::string& filterPattern, std::function<void(const std::filesystem::path&)> onChosen)
{
	auto request = std::make_unique<FileDialogRequest>();
	request->filterName = filterName;
	request->filterPattern = filterPattern;
	request->filter = { request->filterName.c_str(), request->filterPattern.c_str() };
	request->onChosen = std::move(onChosen);

	const auto* filter = &request->filter;

	SDL_ShowOpenFileDialog(OnFileDialogClosed, request.release(), state->window, filter, 1, nullptr, false);
}

void Window::OpenUrl(const std::string& url)
{
	if (!SDL_OpenURL(url.c_str()))
		Logger::Log(LogLevel::Error, "WINDOW", "Couldn't open %s: %s", url.c_str(), SDL_GetError());
}

bool Window::ProcessEvents(Rml::Context* context)
{
	bool running = true;

	SDL_Event event;
	const auto waitMilliseconds = static_cast<Sint32>(std::min(context->GetNextUpdateDelay(), 0.1) * 1000.0);

	bool hasEvent = SDL_WaitEventTimeout(&event, waitMilliseconds);

	while (hasEvent)
	{
		switch (event.type)
		{
		case SDL_EVENT_QUIT: running = false; break;

		case SDL_EVENT_TEXT_EDITING: state->textInputEditor.HandleEdit(event.edit); break;

		case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
			state->renderInterface.SetViewport(event.window.data1, event.window.data2);
			RmlSDL::InputEventHandler(context, state->window, event);
			break;

		default: RmlSDL::InputEventHandler(context, state->window, event); break;
		}

		hasEvent = SDL_PollEvent(&event);
	}

	return running;
}

void Window::BeginFrame()
{
	state->renderInterface.Clear();
	state->renderInterface.BeginFrame();
}

void Window::PresentFrame()
{
	state->renderInterface.EndFrame();
	SDL_GL_SwapWindow(state->window);
}
