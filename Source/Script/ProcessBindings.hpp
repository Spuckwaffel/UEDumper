#pragma once

#include "Script/ScriptEngine.hpp"

#include <sol/forward.hpp>

namespace ProcessBindings
{
	void Register(sol::state& lua, const ScriptEngine::ProcessProvider& processProvider);
}
