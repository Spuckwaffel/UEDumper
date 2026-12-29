#include "Mcp/McpTools.hpp"

#include <format>
#include <stdexcept>

namespace
{
	using Json = nlohmann::json;

	const Json& FixSchema()
	{
		static const Json schema{
			{ "type", "object" },
			{
				"properties",
				{
					{ "script", { { "type", "string" }, { "description", "The whole decryption script in Lua. It replaces the current one, so include the hooks that already work" } } },
					{ "member_offsets", { { "type", "object" }, { "description", "Member offsets, like {\"UObject.ClassPrivate\": \"0x10\"}. null removes one, so it is detected again" } } },
					{ "config",
						{ { "type", "string" }, { "description", "Changes to any engine config setting as TOML with only the keys to change, like \"[NamePool]\\nAutoDetect = false\\nBlocksOffset = 0x10\". get_dump_status shows the whole "
																 "config with every key. AutoDetect = false in [NamePool] or [ObjectArray] keeps the layout you set; otherwise it is detected again. [Engine] Version sets the engine version, "
																 "or \"Auto\". A table in [Offsets] replaces that offset" } } },
					{ "reload_config", { { "type", "boolean" }, { "description", "Load the engine config file again first, after it was edited. The other arguments are applied on top" } } },
					{ "globals", { { "type", "object" }, { "description", "RVAs in the main module, like {\"GObjects\": \"0x4B08490\"}. null removes one, so it is searched for again" } } },
				},
			},
		};

		return schema;
	}

	DumpRepair::Fix ParseFix(const Json& arguments)
	{
		DumpRepair::Fix fix;

		if (arguments.contains("script"))
			fix.script = arguments.at("script").get<std::string>();

		if (arguments.contains("config"))
			fix.configChanges = arguments.at("config").get<std::string>();

		fix.reloadConfig = arguments.value("reload_config", false);

		if (arguments.contains("member_offsets"))
		{
			for (const auto& [memberPath, offset] : arguments.at("member_offsets").items())
				fix.memberOffsets[memberPath] = offset.is_null() ? std::nullopt : std::optional(static_cast<int>(McpTools::ParseAddress(offset)));
		}

		if (arguments.contains("globals"))
		{
			for (const auto& [name, rva] : arguments.at("globals").items())
				fix.globals[name] = rva.is_null() ? std::nullopt : std::optional(McpTools::ParseAddress(rva));
		}

		if (fix.IsEmpty())
			throw std::runtime_error("Pass at least one of script, config, reload_config, member_offsets and globals.");

		return fix;
	}

	McpTools::SessionContext RequireProblem(const McpTools::SessionProvider& sessionProvider)
	{
		auto context = sessionProvider();

		if (context.busy)
			throw std::runtime_error(context.status + " Call get_dump_status again in a few seconds.");

		if (!context.problem || !context.setup)
			throw std::runtime_error("No dump is paused.");

		return context;
	}
}

void McpTools::RegisterRepairTools(McpServer& server, ScriptEngine::ProcessProvider processProvider, SessionProvider sessionProvider)
{
	server.AddTool({
		"get_dump_status",
		"Says whether a dump is running, paused, finished or not started. For a paused dump it returns everything known about the problem: the step, "
		"each check with raw values from the game, the likely causes (names of decryption hooks and member offsets), the addresses found so far, the "
		"current engine config with its path, and the current decryption script. "
		"Decryption scripts fill a table: Decrypt[\"UObject.ClassPrivate\"] = function(value, address) return value ~ 0x1234 end. The function gets the "
		"raw value and the address it was read from and returns the decrypted value. Integers are 64-bit. Bits.Rol64/Ror64/Rol32/Ror32/Bswap64(value, count), "
		"Process.Base() and Process.ReadU64(address) and so on can be used. For encrypted names use UObject.NamePrivate, FField.NamePrivate and FFieldClass.Name: "
		"they get the 8 bytes of that FName (index in the low half); FName.ComparisonIndex applies to every name instead. With a hook on UObject.ClassPrivate, NamePrivate or "
		"OuterPrivate the member offsets come from the engine version and aren't detected, so set the ones that differ. FName.Character gets (character, position, length, wide), and FName.Entry gets "
		"(bytes, index) and returns the text. Find[\"GObjects\"] = function() return address end finds an address.",
		{ { "type", "object" }, { "properties", Json::object() } },
		[processProvider, sessionProvider](const Json&) -> McpToolResult
	{
		const auto context = sessionProvider();

		if (context.busy)
			return { context.status + " Call get_dump_status again in a few seconds." };

		if (context.problem && context.setup)
			return { DumpRepair::Report(McpTools::RequireProcess(processProvider), *context.problem, *context.setup, context.configDirectory) };

		return { context.database ? "The dump is finished." : "No dump has been started." };
	},
	});

	server.AddTool({
		"test_fix",
		"Tries a fix for a paused dump on the live game without saving or changing anything: sets the engine up with it and runs all checks again. "
		"Returns whether it passed and what every check found. Takes a few seconds, longer on large games.",
		FixSchema(),
		[processProvider, sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto fix = ParseFix(arguments);
		const auto context = RequireProblem(sessionProvider);

		return { DumpRepair::Test(McpTools::RequireProcess(processProvider), *context.setup, context.configDirectory, fix) };
	},
	});

	server.AddTool({
		"apply_fix",
		"Saves a fix for the paused dump and continues it. The script is written to Configs/Decryption/<executable>.Repair.lua, so an existing script "
		"stays as it is. Test the fix with test_fix first. The dump runs in the background afterwards; follow it with get_dump_status.",
		FixSchema(),
		[sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto fix = ParseFix(arguments);
		const auto context = RequireProblem(sessionProvider);

		if (!context.applyFix || !context.continueDump)
			return { "This dump can't be continued.", true };

		const auto applied = context.applyFix(fix);

		if (!applied)
			return { applied.error(), true };

		return { *applied + (context.continueDump(false) ? "The dump continues.\n" : "The dump couldn't be continued.\n") };
	},
	});

	server.AddTool({
		"continue_dump",
		"Continues the paused dump with the current engine config. An edited config file is only read with apply_fix and reload_config. With ignore_problem the failed check is skipped; "
		"the dump may then be wrong or incomplete.",
		{
			{ "type", "object" },
			{ "properties", { { "ignore_problem", { { "type", "boolean" }, { "description", "Continue although a check failed (default false)" } } } } },
		},
		[sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto context = RequireProblem(sessionProvider);
		const bool ignoreProblem = arguments.value("ignore_problem", false);

		if (ignoreProblem && !context.problem->canContinueAnyway)
			return { "This problem can't be ignored: " + context.problem->message, true };

		if (!context.continueDump || !context.continueDump(ignoreProblem))
			return { "The dump couldn't be continued.", true };

		return { "The dump continues." };
	},
	});
}
