#include "Script/DecryptionScript.hpp"

#include "Core/Base/Logger.hpp"
#include "Script/ProcessBindings.hpp"

#include <sol/sol.hpp>

#include <expected>
#include <format>
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace
{
	struct ScriptState
	{
		sol::state lua;
		std::vector<sol::protected_function> functions;
		std::mutex mutex;
		std::unordered_set<std::string> reportedHooks;
	};

	void ReportOnce(ScriptState& state, const std::string& hookName, const std::string& message)
	{
		if (!state.reportedHooks.insert(hookName).second)
			return;

		Logger::Log(LogLevel::Error, "DECRYPTION", "%s failed, the raw value is used: %s", hookName.c_str(), message.c_str());
	}

	std::string JoinArguments(const sol::variadic_args& arguments)
	{
		std::string line;

		for (const auto& argument : arguments)
		{
			if (!line.empty())
				line += '\t';

			size_t length = 0;
			const char* text = luaL_tolstring(argument.lua_state(), argument.stack_index(), &length);

			line.append(text, length);
			lua_pop(argument.lua_state(), 1);
		}

		return line;
	}

	std::optional<int64_t> ResultInteger(const sol::protected_function_result& result)
	{
		if (result.get_type() != sol::type::number)
			return std::nullopt;

		lua_State* luaState = result.lua_state();
		lua_pushvalue(luaState, result.stack_index());

		int isInteger = 0;
		const auto integer = lua_tointegerx(luaState, -1, &isInteger);

		lua_pop(luaState, 1);

		if (!isInteger)
			return std::nullopt;

		return integer;
	}

	Decryption::ValueHook MakeValueHook(const std::shared_ptr<ScriptState>& state, const size_t functionIndex, const std::string& hookName)
	{
		return [state, functionIndex, hookName](const uint64_t value, const uint64_t address)
		{
			const std::scoped_lock lock(state->mutex);

			const auto result = state->functions[functionIndex](static_cast<int64_t>(value), static_cast<int64_t>(address));

			if (!result.valid())
			{
				const sol::error error = result;
				ReportOnce(*state, hookName, error.what());

				return value;
			}

			const auto integer = ResultInteger(result);
			if (!integer)
			{
				ReportOnce(*state, hookName, "it has to return an integer");
				return value;
			}

			return static_cast<uint64_t>(*integer);
		};
	}

	Decryption::FindHook MakeFindHook(const std::shared_ptr<ScriptState>& state, const size_t functionIndex, const std::string& hookName)
	{
		return [state, functionIndex, hookName]() -> std::optional<uint64_t>
		{
			const std::scoped_lock lock(state->mutex);

			const auto result = state->functions[functionIndex]();

			if (!result.valid())
			{
				const sol::error error = result;
				Logger::Log(LogLevel::Error, "DECRYPTION", "Find[\"%s\"] failed: %s", hookName.c_str(), error.what());

				return std::nullopt;
			}

			if (result.return_count() == 0 || result.get_type() == sol::type::lua_nil)
				return std::nullopt;

			const auto integer = ResultInteger(result);
			if (!integer)
			{
				Logger::Log(LogLevel::Error, "DECRYPTION", "Find[\"%s\"] has to return an address or nil", hookName.c_str());
				return std::nullopt;
			}

			return static_cast<uint64_t>(*integer);
		};
	}

	Decryption::ExecLookup MakeExecLookup(const std::shared_ptr<ScriptState>& state, const size_t functionIndex, const std::string& classPattern)
	{
		return [state, functionIndex, hookName = std::format("Exec[\"{}\"]", classPattern)](const uint64_t function, const int funcOffset) -> std::optional<uint64_t>
		{
			const std::scoped_lock lock(state->mutex);

			const auto reportOnce = [&](const std::string& message)
			{
				if (state->reportedHooks.insert(hookName).second)
					Logger::Log(LogLevel::Error, "DECRYPTION", "%s failed: %s", hookName.c_str(), message.c_str());
			};

			const auto result = state->functions[functionIndex](static_cast<int64_t>(function), funcOffset);

			if (!result.valid())
			{
				const sol::error error = result;
				reportOnce(error.what());

				return std::nullopt;
			}

			if (result.return_count() == 0 || result.get_type() == sol::type::lua_nil)
				return std::nullopt;

			const auto integer = ResultInteger(result);
			if (!integer)
			{
				reportOnce("it has to return an address or nil");
				return std::nullopt;
			}

			return static_cast<uint64_t>(*integer);
		};
	}

	Decryption::ResolveHook MakeResolveHook(const std::shared_ptr<ScriptState>& state, const size_t functionIndex)
	{
		return [state, functionIndex](const uint32_t index) -> std::optional<std::string>
		{
			const std::scoped_lock lock(state->mutex);

			const std::string hookName(Decryption::resolveHookName);
			const auto result = state->functions[functionIndex](index);

			if (!result.valid())
			{
				const sol::error error = result;
				ReportOnce(*state, hookName, error.what());

				return std::nullopt;
			}

			if (result.get_type() == sol::type::lua_nil || result.get_type() == sol::type::none)
				return std::nullopt;

			if (result.get_type() != sol::type::string)
			{
				ReportOnce(*state, hookName, "it has to return a string or nil");
				return std::nullopt;
			}

			return result.get<std::string>();
		};
	}

	constexpr std::string_view characterLoopSource = R"(
local hook = ...

return function(characters, positions, count, length, wide)
	for index = 1, count do
		local character = hook(characters[index], positions[index], length, wide)

		if math.type(character) ~= "integer" then
			error("it has to return an integer", 0)
		end

		characters[index] = character
	end
end
)";

	std::expected<Decryption::CharacterHook, std::string> MakeCharacterHook(const std::shared_ptr<ScriptState>& state, const size_t functionIndex)
	{
		const auto loaded = state->lua.load(characterLoopSource, "FName.Character loop");

		if (!loaded.valid())
		{
			const sol::error error = loaded;
			return std::unexpected(error.what());
		}

		const sol::protected_function makeLoop = loaded;
		const auto made = makeLoop(state->functions[functionIndex]);

		if (!made.valid() || made.get_type() != sol::type::function)
			return std::unexpected("the FName.Character loop couldn't be set up");

		const size_t loopIndex = state->functions.size();

		state->functions.push_back(made.get<sol::protected_function>());

		return [state, loopIndex](std::vector<uint64_t>& characters, const std::vector<uint64_t>& positions, const uint64_t length, const bool wide)
		{
			const std::scoped_lock lock(state->mutex);

			sol::table table = state->lua.create_table(static_cast<int>(characters.size()), 0);
			sol::table positionTable = state->lua.create_table(static_cast<int>(positions.size()), 0);

			for (size_t index = 0; index < characters.size(); index++)
			{
				table[index + 1] = static_cast<int64_t>(characters[index]);
				positionTable[index + 1] = static_cast<int64_t>(positions[index]);
			}

			const auto result = state->functions[loopIndex](table, positionTable, static_cast<int64_t>(characters.size()), static_cast<int64_t>(length), wide);

			if (!result.valid())
			{
				const sol::error error = result;
				ReportOnce(*state, std::string(Decryption::characterHookName), error.what());

				return;
			}

			for (size_t index = 0; index < characters.size(); index++)
				characters[index] = static_cast<uint64_t>(table.get<int64_t>(index + 1));
		};
	}

	Decryption::NameHook MakeNameHook(const std::shared_ptr<ScriptState>& state, const size_t functionIndex)
	{
		return [state, functionIndex](std::string bytes, const uint32_t index)
		{
			const std::scoped_lock lock(state->mutex);

			const std::string hookName(Decryption::nameEntryHook);
			const auto result = state->functions[functionIndex](bytes, index);

			if (!result.valid())
			{
				const sol::error error = result;
				ReportOnce(*state, hookName, error.what());

				return bytes;
			}

			if (result.get_type() != sol::type::string)
			{
				ReportOnce(*state, hookName, "it has to return a string");
				return bytes;
			}

			return result.get<std::string>();
		};
	}
}

std::filesystem::path DecryptionScript::ResolvePath(const std::string& script, const std::filesystem::path& configDirectory)
{
	if (script.empty())
		return {};

	const std::filesystem::path scriptPath(script);

	return scriptPath.is_absolute() ? scriptPath : configDirectory / scriptPath;
}

std::expected<std::shared_ptr<Decryption>, std::string> DecryptionScript::Load(const EngineConfig& config, const std::filesystem::path& configDirectory, ScriptEngine::ProcessProvider processProvider)
{
	if (config.decryptionScript.empty())
		return nullptr;

	const auto scriptPath = ResolvePath(config.decryptionScript, configDirectory);

	auto state = std::make_shared<ScriptState>();
	auto& lua = state->lua;

	lua.open_libraries(sol::lib::base, sol::lib::string, sol::lib::table, sol::lib::math, sol::lib::utf8);

	ProcessBindings::Register(lua, processProvider);

	lua.set_function("Log", [](const sol::variadic_args arguments) { Logger::Log(LogLevel::Info, "DECRYPTION", "%s", JoinArguments(arguments).c_str()); });

	lua["print"] = lua["Log"];

	sol::table hooks = lua.create_named_table("Decrypt");
	sol::table findHooks = lua.create_named_table("Find");
	sol::table execHooks = lua.create_named_table("Exec");

	const auto result = lua.safe_script_file(scriptPath.string(), sol::script_pass_on_error);

	if (!result.valid())
	{
		const sol::error error = result;
		return std::unexpected(std::format("The decryption script {} failed: {}", scriptPath.string(), error.what()));
	}

	auto decryption = std::make_shared<Decryption>();

	for (const auto& [key, value] : hooks)
	{
		if (!key.is<std::string>() || value.get_type() != sol::type::function)
			return std::unexpected(std::format("{}: every Decrypt entry has to be Decrypt[\"Hook.Name\"] = function", scriptPath.string()));

		const auto hookName = key.as<std::string>();
		const size_t functionIndex = state->functions.size();

		state->functions.push_back(value.as<sol::protected_function>());

		if (hookName == Decryption::nameEntryHook)
			decryption->SetNameHook(MakeNameHook(state, functionIndex));
		else if (hookName == Decryption::resolveHookName)
			decryption->SetResolveHook(MakeResolveHook(state, functionIndex));
		else if (hookName == Decryption::characterHookName)
		{
			auto characterHook = MakeCharacterHook(state, functionIndex);

			if (!characterHook)
				return std::unexpected(std::format("{}: {}", scriptPath.string(), characterHook.error()));

			decryption->SetCharacterHook(std::move(*characterHook));
		}
		else if (std::ranges::contains(Decryption::pointNames, hookName) || Decryption::IsMemberPathSyntax(hookName))
			decryption->SetHook(hookName, MakeValueHook(state, functionIndex, hookName));
		else
			return std::unexpected(std::format("{}: Decrypt[\"{}\"] isn't a known hook", scriptPath.string(), hookName));
	}

	for (const auto& [key, value] : findHooks)
	{
		if (!key.is<std::string>() || value.get_type() != sol::type::function)
			return std::unexpected(std::format("{}: every Find entry has to be Find[\"Name\"] = function", scriptPath.string()));

		const auto hookName = key.as<std::string>();
		const size_t functionIndex = state->functions.size();

		state->functions.push_back(value.as<sol::protected_function>());

		if (!decryption->SetFindHook(hookName, MakeFindHook(state, functionIndex, hookName)))
			return std::unexpected(std::format("{}: Find[\"{}\"] isn't known; use GNames, GObjects, GWorld, GEngine, ProcessEvent, DrawTransition or WorldSignificanceManagers", scriptPath.string(), hookName));
	}

	for (const auto& [key, value] : execHooks)
	{
		constexpr int64_t maximumOffset = 0x10000;

		const bool isFunction = value.get_type() == sol::type::function;
		const auto offset = value.is<int64_t>() ? value.as<int64_t>() : 0;

		if (!key.is<std::string>() || (!isFunction && (offset <= 0 || offset >= maximumOffset)))
			return std::unexpected(std::format("{}: every Exec entry has to be Exec[\"ClassName\"] = an offset or a function", scriptPath.string()));

		Decryption::ExecHook hook{ .classPattern = key.as<std::string>() };

		if (isFunction)
		{
			hook.lookup = MakeExecLookup(state, state->functions.size(), hook.classPattern);
			state->functions.push_back(value.as<sol::protected_function>());
		}
		else
		{
			hook.offset = static_cast<int>(offset);
		}

		decryption->AddExecHook(std::move(hook));
	}

	std::string hookNames;

	for (const auto& name : decryption->HookNames())
		hookNames += (hookNames.empty() ? "" : ", ") + name;

	Logger::Log(LogLevel::Info, "DECRYPTION", "Loaded %s: %s", scriptPath.string().c_str(), hookNames.empty() ? "no hooks" : hookNames.c_str());

	return decryption;
}
