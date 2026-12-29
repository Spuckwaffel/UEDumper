#pragma once

#include "Script/ScriptEngine.hpp"

#include <RmlUi/Core/DataModelHandle.h>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Rml
{
	class Event;
}

namespace ScriptWindow
{
	struct Task
	{
		std::function<ScriptResult()> run;
		std::function<void()> stop;
		std::function<std::string()> activity;
	};

	struct Suggestion
	{
		std::string name;
		std::string detail;
		std::string origin;
		std::string arguments;
	};

	struct Suggestions
	{
		size_t start = 0;
		bool canUseLibrary = true;
		std::vector<Suggestion> entries;
	};

	struct Handlers
	{
		std::function<std::unique_ptr<ScriptEngine>()> createEngine;
		std::function<bool()> hasDump;
		std::function<std::expected<std::string, std::string>(const std::string& source, const std::string& name)> exportScript;
		std::filesystem::path decryptionFolder;
		std::function<std::filesystem::path()> usedDecryption;
		std::function<bool(const std::filesystem::path& path)> useDecryption;
		std::function<Task(const std::filesystem::path& path)> testDecryption;
		std::function<Suggestions(const std::string& source, size_t cursor, bool isDecryption)> suggest;
	};

	void SetHandlers(Handlers handlers);

	void Bind(Rml::DataModelConstructor& constructor);

	void Update();

	void OpenDecryption(const std::filesystem::path& path);

	bool HandleKey(Rml::Event& event);

	[[nodiscard]] bool IsRunning();

	void Shutdown();
}
