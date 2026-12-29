#pragma once

#include "Core/Engine/Engine.hpp"
#include "Core/Reflection/Database.hpp"
#include "Core/System/Process.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

struct ScriptResult
{
	bool succeeded = false;
	bool stopped = false;
	std::string output;
	std::string returnValue;
	std::string error;
};

class ScriptEngine
{
public:
	struct GameContext
	{
		Engine* engine = nullptr;
		const Reflection::Database* database = nullptr;
		uint64_t generation = 0;
	};

	using OutputHandler = std::function<void(const std::string& text)>;

	using ProcessProvider = std::function<const Process*()>;

	using GameProvider = std::function<GameContext()>;

	explicit ScriptEngine(ProcessProvider processProvider, GameProvider gameProvider = {});

	ScriptEngine(const ScriptEngine&) = delete;

	ScriptEngine& operator=(const ScriptEngine&) = delete;

	~ScriptEngine();

	ScriptResult Run(const std::string& code, const std::string& chunkName = "script");

	void SetTimeLimit(std::chrono::milliseconds limit) { timeLimit = limit; }

	void RemoveTimeLimit() { timeLimit.reset(); }

	void SetOutputHandler(OutputHandler handler) { outputHandler = std::move(handler); }

	void RequestStop() { stopRequested = true; }

private:
	struct LuaState;

	void CreateState();

	ProcessProvider processProvider;
	GameProvider gameProvider;
	void Write(const std::string& text);

	std::optional<std::chrono::milliseconds> timeLimit = std::chrono::milliseconds(5000);
	OutputHandler outputHandler;
	std::atomic<bool> stopRequested = false;
	std::unique_ptr<LuaState> luaState;
};
