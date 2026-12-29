#include "Script/ScriptEngine.hpp"

#include "Core/Base/Logger.hpp"
#include "Script/GameBindings.hpp"
#include "Script/ProcessBindings.hpp"

#include <sol/sol.hpp>

#include <algorithm>
#include <stdexcept>
#include <thread>

struct ScriptEngine::LuaState
{
	sol::state lua;
	std::string output;
};

namespace
{
	constexpr int hookInstructionInterval = 10000;

	constexpr const char* stoppedMessage = "the script was stopped";
	constexpr const char* overTimeMessage = "the script ran longer than its time limit and was stopped";

	using Clock = std::chrono::steady_clock;

	struct RunControl
	{
		std::optional<Clock::time_point> deadline;
		const std::atomic<bool>* stopRequested = nullptr;

		[[nodiscard]] const char* StopReason() const
		{
			if (stopRequested && *stopRequested)
				return stoppedMessage;

			return deadline && Clock::now() > *deadline ? overTimeMessage : nullptr;
		}
	};

	thread_local RunControl runControl;

	void StopWhenNeeded(lua_State* luaState, lua_Debug*)
	{
		const auto* reason = runControl.StopReason();
		if (!reason)
			return;

		lua_sethook(luaState, &StopWhenNeeded, LUA_MASKCOUNT, 1);
		luaL_error(luaState, "%s", reason);
	}

	void Sleep(const double milliseconds)
	{
		constexpr auto checkInterval = std::chrono::milliseconds(20);
		constexpr double maximumMilliseconds = 3600000;

		const auto duration = std::chrono::duration<double, std::milli>(std::clamp(milliseconds, 0.0, maximumMilliseconds));
		const auto wakeTime = Clock::now() + std::chrono::duration_cast<Clock::duration>(duration);

		while (Clock::now() < wakeTime)
		{
			if (const auto* reason = runControl.StopReason())
				throw std::runtime_error(reason);

			std::this_thread::sleep_until(std::min(wakeTime, Clock::now() + checkInterval));
		}
	}

	std::string ToDisplayString(lua_State* luaState, const int index)
	{
		size_t length = 0;
		const char* text = luaL_tolstring(luaState, index, &length);

		std::string result(text, length);
		lua_pop(luaState, 1);

		return result;
	}

	std::string JoinArguments(const sol::variadic_args& arguments)
	{
		std::string line;

		for (const auto& argument : arguments)
		{
			if (!line.empty())
				line += '\t';

			line += ToDisplayString(argument.lua_state(), argument.stack_index());
		}

		return line;
	}
}

ScriptEngine::ScriptEngine(ProcessProvider processProvider, GameProvider gameProvider) : processProvider(std::move(processProvider)), gameProvider(std::move(gameProvider))
{
	CreateState();
}

ScriptEngine::~ScriptEngine() = default;

void ScriptEngine::CreateState()
{
	luaState = std::make_unique<LuaState>();

	auto& lua = luaState->lua;

	lua.open_libraries(sol::lib::base, sol::lib::coroutine, sol::lib::string, sol::lib::table, sol::lib::math, sol::lib::utf8);

	lua.set_function("print", [this](const sol::variadic_args arguments) { Write(JoinArguments(arguments) + '\n'); });

	lua.set_function("Log", [this](const sol::variadic_args arguments)
	{
		const auto message = JoinArguments(arguments);

		Logger::Log(LogLevel::Info, "LUA", "%s", message.c_str());

		Write(message + '\n');
	});

	lua.set_function("Sleep", &Sleep);

	ProcessBindings::Register(lua, processProvider);

	GameBindings::Register(lua, gameProvider);
}

void ScriptEngine::Write(const std::string& text)
{
	if (outputHandler)
		outputHandler(text);
	else
		luaState->output += text;
}

ScriptResult ScriptEngine::Run(const std::string& code, const std::string& chunkName)
{
	auto& lua = luaState->lua;

	luaState->output.clear();
	runControl = { timeLimit ? std::optional(Clock::now() + *timeLimit) : std::nullopt, &stopRequested };

	lua_sethook(lua.lua_state(), &StopWhenNeeded, LUA_MASKCOUNT, hookInstructionInterval);

	auto result = lua.safe_script(code, sol::script_pass_on_error, chunkName);

	lua_sethook(lua.lua_state(), nullptr, 0, 0);
	runControl = {};

	ScriptResult scriptResult;
	scriptResult.output = std::move(luaState->output);
	scriptResult.succeeded = result.valid();
	scriptResult.stopped = !result.valid() && stopRequested;

	if (!result.valid())
	{
		const sol::error error = result;
		scriptResult.error = error.what();

		return scriptResult;
	}

	for (int index = 0; index < result.return_count(); index++)
	{
		if (index > 0)
			scriptResult.returnValue += '\t';

		scriptResult.returnValue += ToDisplayString(lua.lua_state(), result.stack_index() + index);
	}

	return scriptResult;
}
