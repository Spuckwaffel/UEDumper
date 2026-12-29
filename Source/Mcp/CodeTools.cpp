#include "Mcp/McpTools.hpp"

#include "Core/Code/CodeReport.hpp"
#include "Core/Code/CodeSearch.hpp"

#include <algorithm>
#include <memory>

namespace
{
	using Json = nlohmann::json;

	constexpr size_t maximumResults = 500;
	constexpr size_t maximumInstructions = 2000;

	struct CachedSearch
	{
		const Process* process = nullptr;
		uint32_t processId = 0;
		std::unique_ptr<CodeSearch> search;
	};

	const CodeSearch& SearchFor(CachedSearch& cache, const Process& process)
	{
		if (!cache.search || cache.process != &process || cache.processId != process.Id())
			cache = { &process, process.Id(), std::make_unique<CodeSearch>(process) };

		return *cache.search;
	}

	CodeReport::Labels LabelsFor(const Process& process, const McpTools::SessionContext& context)
	{
		CodeReport::Labels labels;

		if (context.config)
		{
			for (const auto* name : { "GNames", "GObjects", "GWorld", "GEngine", "ProcessEvent" })
			{
				if (const auto rva = Engine::ResolveRva(*context.config, &process, name))
					labels[process.MainModule().baseAddress + rva] = name;
			}
		}

		if (!context.database)
			return labels;

		for (const auto& package : context.database->Packages())
		{
			for (const auto* structures : { &package.classes, &package.structs })
			{
				for (const auto& structure : *structures)
				{
					for (const auto& function : structure.functions)
					{
						if (function.binaryOffset)
							labels.emplace(process.MainModule().baseAddress + function.binaryOffset, function.fullName);
					}
				}
			}
		}

		return labels;
	}

	size_t Limit(const Json& arguments, const char* name, const size_t defaultValue, const size_t maximum)
	{
		return std::clamp<size_t>(arguments.value(name, defaultValue), 1, maximum);
	}
}

void McpTools::RegisterCodeTools(McpServer& server, ScriptEngine::ProcessProvider processProvider, SessionProvider sessionProvider)
{
	const auto cache = std::make_shared<CachedSearch>();

	const Json addressSchema{ { "type", "string" }, { "description", "Address in hex (0x...) or decimal. Add the main module's base to an RVA" } };

	server.AddTool({
		"find_strings",
		"Finds text in the main module (8-bit and UTF-16, case-insensitive), with the instructions that use it and the functions they are in. "
		"Works without a dump. Log messages and console commands of the engine are good starting points to find the code that reads GObjects, names or members.",
		{
			{ "type", "object" },
			{
				"properties",
				{
					{ "text", { { "type", "string" }, { "description", "Part of the string" } } },
					{ "limit", { { "type", "integer" }, { "description", "Most strings to return (default 50)" } } },
					{ "references", { { "type", "boolean" }, { "description", "Also list the code that uses them (default true)" } } },
				},
			},
			{ "required", Json::array({ "text" }) },
		},
		[cache, processProvider, sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto& process = McpTools::RequireProcess(processProvider);
		const auto labels = LabelsFor(process, sessionProvider());

		return { CodeReport::Strings(process, SearchFor(*cache, process), arguments.at("text").get<std::string>(), Limit(arguments, "limit", 50, maximumResults), arguments.value("references", true), labels) };
	},
	});

	server.AddTool({
		"disassemble",
		"Prints the assembly at an address in the game, with the addresses, strings and known names the instructions use. "
		"Without count, the whole function that contains the address is printed.",
		{
			{ "type", "object" },
			{
				"properties",
				{
					{ "address", addressSchema },
					{ "count", { { "type", "integer" }, { "description", "Number of instructions from the address on (default: the whole function)" } } },
				},
			},
			{ "required", Json::array({ "address" }) },
		},
		[cache, processProvider, sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto& process = McpTools::RequireProcess(processProvider);
		const auto address = McpTools::ParseAddress(arguments.at("address"));
		const size_t count = arguments.contains("count") ? Limit(arguments, "count", 1, maximumInstructions) : 0;
		const auto text = CodeReport::Disassembly(process, SearchFor(*cache, process), address, count, LabelsFor(process, sessionProvider()));

		return text ? McpToolResult{ *text } : McpToolResult{ text.error(), true };
	},
	});

	server.AddTool({
		"find_references",
		"Finds the code and data in the main module that uses an address: calls and jumps to a function, reads and writes of a global, and pointers to it such as vtable entries.",
		{
			{ "type", "object" },
			{
				"properties",
				{
					{ "address", addressSchema },
					{ "limit", { { "type", "integer" }, { "description", "Most references to return (default 100)" } } },
				},
			},
			{ "required", Json::array({ "address" }) },
		},
		[cache, processProvider, sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto& process = McpTools::RequireProcess(processProvider);
		const auto address = McpTools::ParseAddress(arguments.at("address"));

		return { CodeReport::References(process, SearchFor(*cache, process), address, Limit(arguments, "limit", 100, maximumResults), LabelsFor(process, sessionProvider())) };
	},
	});
}
