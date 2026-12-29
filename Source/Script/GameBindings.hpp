#pragma once

#include "Script/ScriptEngine.hpp"

#include <sol/forward.hpp>

namespace GameBindings
{
	void Register(sol::state& lua, ScriptEngine::GameProvider gameProvider);
}
