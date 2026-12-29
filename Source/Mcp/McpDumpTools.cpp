#include "Mcp/McpTools.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/Dump/DumpProgress.hpp"
#include "Core/Detection/OffsetFinder.hpp"
#include "Core/Dump/NameDump.hpp"
#include "Core/Dump/ObjectDump.hpp"
#include "Core/Dump/VTableDump.hpp"
#include "Core/Export/IdaMappingGenerator.hpp"
#include "Core/Export/Languages/LanguageGenerator.hpp"
#include "Core/Dumpspace/DumpspaceConfigs.hpp"
#include "Core/Engine/Engine.hpp"
#include "Core/Export/DumpspaceGenerator.hpp"
#include "Core/Export/FeatureFlags.hpp"
#include "Core/Export/MdkGenerator.hpp"
#include "Core/Export/SdkGenerator.hpp"
#include "Core/Layout/MemberOffsets.hpp"
#include "Core/Live/Values.hpp"
#include "Core/Objects/UClass.hpp"
#include "Core/Objects/UObject.hpp"
#include "Core/System/BytePattern.hpp"
#include "Core/System/PatternScanner.hpp"
#include "Script/DecryptionScript.hpp"
#include "Script/Export/DecryptionExporter.hpp"
#include "Script/Export/ExportTargets.hpp"
#include "Script/GameTypes.hpp"

#include <algorithm>
#include <expected>
#include <format>
#include <stdexcept>
#include <unordered_map>

namespace
{
	constexpr std::string_view downloadsOff = "Config downloads from Dumpspace are off. Only the user can turn them on, in UEDumper under Help, About & settings, Dumpspace (or by running UEDumperCLI download-config).";

	using Json = nlohmann::json;

	constexpr int defaultResultCount = 50;
	constexpr int maximumResultCount = 500;
	constexpr int defaultInspectDepth = 1;
	constexpr int maximumInspectDepth = 3;
	constexpr int maximumSuperDepth = 64;
	constexpr size_t rawPreviewSize = 16;
	constexpr uint64_t outParameterFlag = 0x100;
	constexpr uint64_t returnParameterFlag = 0x400;

	const std::vector<std::string> generateOutputs{ "sdk", "internal_sdk", "mdk", "dumpspace", "ida_mappings", "names", "objects", "vtables" };

	std::string Join(const std::vector<std::string>& values)
	{
		return values.empty() ? "none" : TextHelpers::JoinNames(values);
	}

	bool ContainsLowercase(std::string_view text, const std::string& loweredQuery)
	{
		return TextHelpers::Lowercase(std::string(text)).find(loweredQuery) != std::string::npos;
	}

	int ResultCount(const Json& arguments)
	{
		return std::clamp(arguments.value("limit", defaultResultCount), 1, maximumResultCount);
	}

	const EngineConfig& RequireConfig(const McpTools::SessionContext& context)
	{
		if (context.busy || !context.config)
			throw std::runtime_error("UEDumper is busy with a dump or an export. Try again when it finishes.");

		return *context.config;
	}

	Engine& RequireEngine(const McpTools::SessionContext& context)
	{
		if (context.busy)
			throw std::runtime_error("UEDumper is busy with a dump or an export. Try again when it finishes.");

		if (!context.engine)
			throw std::runtime_error("UEDumper isn't reading the game's engine. Attach to the game and dump it first.");

		return *context.engine;
	}

	const Reflection::Struct* FindStructByName(const Reflection::Database& database, const std::string& name)
	{
		if (const auto* structure = GameTypes::FindStruct(database, name))
			return structure;

		for (const auto& package : database.Packages())
		{
			for (const auto* structures : { &package.structs, &package.classes })
			{
				const auto found = std::ranges::find_if(*structures, [&name](const Reflection::Struct& structure) { return EngineName::Equals(structure.fullName, name); });

				if (found != structures->end())
					return &*found;
			}
		}

		return nullptr;
	}

	const Reflection::Enum* FindEnumByName(const Reflection::Database& database, const std::string& name)
	{
		if (const auto* enumeration = GameTypes::FindEnum(database, name))
			return enumeration;

		for (const auto& package : database.Packages())
		{
			const auto found = std::ranges::find_if(package.enums, [&name](const Reflection::Enum& enumeration) { return EngineName::Equals(enumeration.fullName, name); });

			if (found != package.enums.end())
				return &*found;
		}

		return nullptr;
	}

	const Reflection::Struct* ObjectStruct(Engine& engine, const Reflection::Database& database, const uint64_t objectAddress)
	{
		UStruct currentClass = UObject(&engine, objectAddress).Class();

		for (int depth = 0; currentClass && depth < maximumSuperDepth; depth++)
		{
			const auto path = currentClass.PathName();

			for (const auto& package : database.Packages())
			{
				const auto found = std::ranges::find_if(package.classes, [&path](const Reflection::Struct& structure) { return EngineName::Equals(structure.fullName, path); });

				if (found != package.classes.end())
					return &*found;
			}

			currentClass = currentClass.Super();
		}

		return nullptr;
	}

	std::string MemberText(const Reflection::Member& member)
	{
		std::string text = std::format("0x{:04X} 0x{:04X} {} {}", member.offset, member.size, member.type.ToCpp(false), member.name);

		if (member.isBit)
			text += std::format(" : 1 (bit {})", member.bitOffset);
		else if (member.arrayDim > 1)
			text += std::format("[{}]", member.arrayDim);

		return text;
	}

	std::string FunctionText(const Reflection::Function& function)
	{
		std::string parameters;

		for (const auto& parameter : function.parameters)
		{
			if (parameter.propertyFlags & returnParameterFlag)
				continue;

			const auto* direction = parameter.propertyFlags & outParameterFlag ? "out " : "";

			parameters += std::format("{}{}{} {}", parameters.empty() ? "" : ", ", direction, parameter.type.ToCpp(false), parameter.name);
		}

		const auto returnType = function.returnOffset < 0 ? std::string("void") : function.returnType.ToCpp(false);

		std::string text = std::format("{} {}({}) [{}]", returnType, function.cppName, parameters, function.functionFlags);

		if (function.binaryOffset)
			text += std::format(" RVA 0x{:X}", function.binaryOffset);

		if (function.customExecOffset)
			text += std::format(" {} RVA 0x{:X}", function.customExecClass, function.customExecOffset);

		return text;
	}

	std::string DescribeStruct(const Reflection::Struct& structure)
	{
		std::string superChain;

		for (const auto* super : structure.supers)
			superChain += " : " + super->cppName;

		std::string text = std::format("{} {}{}\n", structure.isClass ? "class" : "struct", structure.cppName, superChain);
		text += std::format("Path: {}\n", structure.fullName);

		if (structure.owningPackage)
			text += std::format("Package: {}\n", structure.owningPackage->packageName);

		text += std::format("Size: 0x{:X}, inherited 0x{:X}\n", structure.maxSize, structure.InheritedSize());

		text += "\nMembers (offset, size, type, name):\n";

		for (const auto& member : structure.definedMembers)
		{
			if (!member.missed)
				text += "  " + MemberText(member) + "\n";
		}

		if (structure.functions.empty())
			return text;

		text += "\nFunctions:\n";

		for (const auto& function : structure.functions)
			text += "  " + FunctionText(function) + "\n";

		return text;
	}

	std::string DescribeEnum(const Reflection::Enum& enumeration)
	{
		std::string text = std::format("enum {} : {}\n", enumeration.cppName, enumeration.type);
		text += std::format("Path: {}\n", enumeration.fullName);

		if (enumeration.owningPackage)
			text += std::format("Package: {}\n", enumeration.owningPackage->packageName);

		text += "\nValues:\n";

		for (const auto& [name, value] : enumeration.members)
			text += std::format("  {} = {}\n", name, value);

		return text;
	}

	std::string ObjectText(Engine& engine, const uint64_t objectAddress)
	{
		if (!objectAddress)
			return "null";

		const UObject object(&engine, objectAddress);

		return std::format("0x{:X} {} {}", objectAddress, object.Class().NameString(), object.NameString());
	}

	std::string RawText(const std::span<const std::byte> bytes)
	{
		std::string text = "bytes";

		for (size_t index = 0; index < std::min(bytes.size(), rawPreviewSize); index++)
			text += std::format(" {:02X}", std::to_integer<uint8_t>(bytes[index]));

		if (bytes.size() > rawPreviewSize)
			text += " ...";

		return text;
	}

	std::string FieldText(Engine& engine, const Live::FieldValue& field)
	{
		const auto& member = *field.GetInfo();

		if (member.isBit)
			return field.As<bool>() ? "true" : "false";

		if (member.type.kind == PropertyKind::BoolProperty)
			return field.As<uint8_t>() != 0 ? "true" : "false";

		if (field.IsEnum())
			return field.AsEnum().ToString();

		if (member.arrayDim > 1)
			return RawText(field.GetBytes());

		switch (member.type.kind)
		{
		case PropertyKind::FloatProperty: return std::format("{}", field.As<float>());
		case PropertyKind::DoubleProperty: return std::format("{}", field.As<double>());
		case PropertyKind::ByteProperty: return std::to_string(field.As<uint8_t>());
		case PropertyKind::Int8Property: return std::to_string(field.As<int8_t>());
		case PropertyKind::Int16Property: return std::to_string(field.As<int16_t>());
		case PropertyKind::UInt16Property: return std::to_string(field.As<uint16_t>());
		case PropertyKind::IntProperty: return std::to_string(field.As<int32_t>());
		case PropertyKind::UInt32Property: return std::to_string(field.As<uint32_t>());
		case PropertyKind::Int64Property: return std::to_string(field.As<int64_t>());
		case PropertyKind::UInt64Property: return std::to_string(field.As<uint64_t>());
		case PropertyKind::NameProperty:
		case PropertyKind::StrProperty:
		case PropertyKind::TextProperty: return "\"" + field.AsString() + "\"";
		case PropertyKind::ObjectProperty:
		case PropertyKind::ClassProperty: return ObjectText(engine, field.As<uint64_t>());

		case PropertyKind::WeakObjectProperty:
		{
			const auto reference = field.AsWeakObject();

			return std::format("{} (index {}, serial {})", ObjectText(engine, engine.ObjectAt(reference.objectIndex).Address()), reference.objectIndex, reference.serialNumber);
		}

		case PropertyKind::ArrayProperty:
		{
			const auto header = Live::ParseArrayHeader(field.GetBytes());

			if (!header)
				return RawText(field.GetBytes());

			return std::format("{} elements, data 0x{:X}", header->count, header->data);
		}

		default: return RawText(field.GetBytes());
		}
	}

	std::optional<std::string> ObjectHeaderText(Engine& engine, const UObject& object, const int offset)
	{
		const auto& objectOffsets = engine.Offsets().object;

		if (offset == 0)
			return std::format("0x{:X}", engine.GetProcess().Read<uint64_t>(object.Address()));

		if (offset == objectOffsets.objectFlags)
			return std::format("0x{:X}", object.Flags());

		if (offset == objectOffsets.internalIndex)
			return std::to_string(object.Index());

		if (offset == objectOffsets.classPrivate)
			return ObjectText(engine, object.Class().Address());

		if (offset == objectOffsets.outerPrivate)
			return ObjectText(engine, object.Outer().Address());

		if (offset == objectOffsets.namePrivate)
			return "\"" + object.NameString() + "\"";

		return std::nullopt;
	}

	void AppendFields(std::string& text, Engine& engine, const Live::StructValue& structure, const UObject* object, const int depth, const int indent)
	{
		const auto fieldCount = structure.GetFieldCount();
		const std::string padding(static_cast<size_t>(indent) * 2, ' ');

		for (size_t index = 0; index < fieldCount; index++)
		{
			const auto field = structure.GetAt(index);

			if (!field || field.IsPadding())
				continue;

			const auto& member = *field.GetInfo();
			const auto bitSuffix = member.isBit ? std::string(" : 1") : std::string();
			const auto prefix = std::format("{}0x{:04X} {} {}{}", padding, field.GetOffset(), field.GetTypeName(), field.GetName(), bitSuffix);

			if (object)
			{
				if (const auto headerText = ObjectHeaderText(engine, *object, field.GetOffset()))
				{
					text += std::format("{} = {}\n", prefix, *headerText);
					continue;
				}
			}

			if (!field.IsStruct() || member.arrayDim > 1)
			{
				text += std::format("{} = {}\n", prefix, FieldText(engine, field));
				continue;
			}

			const auto nested = field.AsStruct();

			if (!nested || depth <= 0)
			{
				text += std::format("{} = {{...}} at 0x{:X}\n", prefix, field.GetAddress());
				continue;
			}

			text += prefix + "\n";

			AppendFields(text, engine, nested, nullptr, depth - 1, indent + 1);
		}
	}

	std::vector<std::string> LanguageKeys()
	{
		std::vector<std::string> keys;

		for (const auto& info : Languages::all)
			keys.emplace_back(info.key);

		return keys;
	}

	const std::vector<std::string> languageKeys = LanguageKeys();

	std::expected<std::filesystem::path, std::string> GenerateOutput(const std::string& output, const Language language, const McpTools::SessionContext& context, const Reflection::Database& database, DumpProgress& progress)
	{
		const auto& config = *context.config;
		const auto& directory = context.projectDirectory;

		if (output == "sdk")
		{
			if (const auto written = LanguageGenerator::GenerateSdk(database, config, directory, language, context.exportOptions, progress); !written)
				return std::unexpected(written.error());

			return directory / Languages::FolderName("SDK", language);
		}

		if (output == "internal_sdk")
		{
			const auto runtimeTarget = ExportTargets::InternalSdk(config, context.engine, context.configDirectory);

			if (!runtimeTarget)
				return std::unexpected(runtimeTarget.error());

			if (!SdkGenerator::Generate(database, config, directory, FeatureFlags::Sdk::ExperimentalInternal, *runtimeTarget, context.exportOptions, progress))
				return std::unexpected("Writing the internal SDK failed. get_log has the details.");

			return directory / SdkGenerator::OutputFolderName(FeatureFlags::Sdk::ExperimentalInternal);
		}

		if (output == "mdk")
		{
			const Process* process = context.engine ? &context.engine->GetProcess() : nullptr;
			const auto testTarget = ExportTargets::Mdk(config, process, context.configDirectory, language);

			if (!testTarget)
				return std::unexpected(testTarget.error());

			if (const auto written = LanguageGenerator::GenerateMdk(database, config, directory, language, *testTarget, context.exportOptions, progress); !written)
				return std::unexpected(written.error());

			return directory / Languages::FolderName("MDK", language);
		}

		if (output == "dumpspace")
		{
			const auto decryptionScriptPath = DecryptionScript::ResolvePath(config.decryptionScript, context.configDirectory);

			if (!DumpspaceGenerator::Generate(database, config, directory, decryptionScriptPath, progress))
				return std::unexpected("Writing the Dumpspace files failed. get_log has the details.");

			return directory;
		}

		if (output == "ida_mappings")
		{
			if (!IdaMappingGenerator::Generate(database, config, context.engine, directory, progress))
				return std::unexpected("Writing the IDA mappings failed. get_log has the details.");

			return IdaMappingGenerator::OutputPath(directory);
		}

		if (output == "vtables")
		{
			if (!context.engine)
				return std::unexpected("The vtable dump needs the running game. Run dump first.");

			if (!VTableDump::Generate(*context.engine, directory, progress))
				return std::unexpected("Writing VTables.txt failed. get_log has the details.");

			return directory / "VTables.txt";
		}

		if (output == "objects")
		{
			if (!context.engine)
				return std::unexpected("The GObjects dump needs the running game. Run dump first.");

			if (!ObjectDump::Generate(*context.engine, directory, progress))
				return std::unexpected("Writing GObjects.txt failed. get_log has the details.");

			return directory / "GObjects.txt";
		}

		if (!NameDump::Generate(*context.names, directory, progress))
			return std::unexpected("Writing FNames.txt failed. get_log has the details.");

		return directory / "FNames.txt";
	}
}

void McpTools::RegisterDumpTools(McpServer& server, ScriptEngine::ProcessProvider processProvider, SessionProvider sessionProvider)
{
	server.AddTool({
		"find_types",
		"Searches the dumped classes, structs, enums and functions whose C++ name or full path contains the query (case-insensitive). "
		"Use get_type for the layout of one result.",
		{
			{ "type", "object" },
			{
				"properties",
				{
					{ "query", { { "type", "string" }, { "description", "Part of the name, such as \"PlayerController\"" } } },
					{ "kinds", { { "type", "array" }, { "items", { { "type", "string" }, { "enum", Json::array({ "class", "struct", "enum", "function" }) } } }, { "description", "Kinds to search (default all)" } } },
					{ "limit", { { "type", "integer" }, { "minimum", 1 }, { "maximum", maximumResultCount } } },
				},
			},
			{ "required", Json::array({ "query" }) },
		},
		[sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto& database = RequireDatabase(sessionProvider());
		const auto query = TextHelpers::Lowercase(arguments.at("query").get<std::string>());
		const auto kinds = arguments.value("kinds", std::vector<std::string>{ "class", "struct", "enum", "function" });
		const auto limit = static_cast<size_t>(ResultCount(arguments));

		const auto wants = [&kinds](const std::string_view kind) { return std::ranges::find(kinds, kind) != kinds.end(); };

		std::vector<std::string> lines;
		size_t matchCount = 0;

		const auto add = [&](std::string line)
		{
			matchCount++;

			if (lines.size() < limit)
				lines.push_back(std::move(line));
		};

		for (const auto& package : database.Packages())
		{
			for (const auto* structures : { &package.classes, &package.structs })
			{
				for (const auto& structure : *structures)
				{
					const auto* kind = structure.isClass ? "class" : "struct";

					if (wants(kind) && (ContainsLowercase(structure.cppName, query) || ContainsLowercase(structure.fullName, query)))
						add(std::format("{} {} ({}) size 0x{:X}", kind, structure.cppName, structure.fullName, structure.maxSize));

					if (!wants("function"))
						continue;

					for (const auto& function : structure.functions)
					{
						if (ContainsLowercase(function.cppName, query) || ContainsLowercase(function.fullName, query))
							add(std::format("function {}::{} ({})", structure.cppName, function.cppName, function.fullName));
					}
				}
			}

			if (!wants("enum"))
				continue;

			for (const auto& enumeration : package.enums)
			{
				if (ContainsLowercase(enumeration.cppName, query) || ContainsLowercase(enumeration.fullName, query))
					add(std::format("enum {} ({}) {} values", enumeration.cppName, enumeration.fullName, enumeration.members.size()));
			}
		}

		if (lines.empty())
			return { "Nothing matches." };

		std::string text = std::format("{} of {} matches:\n", lines.size(), matchCount);

		for (const auto& line : lines)
			text += line + "\n";

		return { text };
	},
	});

	server.AddTool({
		"get_type",
		"Shows one dumped type by C++ name (AActor, FVector, EObjectFlags) or full path: for classes and structs the supers, size, "
		"own members with offset, size and type, and functions with their parameters; for enums the values.",
		{
			{ "type", "object" },
			{ "properties", { { "name", { { "type", "string" }, { "description", "C++ name or full path" } } } } },
			{ "required", Json::array({ "name" }) },
		},
		[sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto& database = RequireDatabase(sessionProvider());
		const auto name = arguments.at("name").get<std::string>();

		if (const auto* structure = FindStructByName(database, name))
			return { DescribeStruct(*structure) };

		if (const auto* enumeration = FindEnumByName(database, name))
			return { DescribeEnum(*enumeration) };

		return { name + " isn't a class, struct or enum in the dump. find_types searches by part of the name.", true };
	},
	});

	server.AddTool({
		"find_objects",
		"Searches the live objects (GObjects) of the attached game by name, class or exact path. Returns each object's address, class and path.",
		{
			{ "type", "object" },
			{
				"properties",
				{
					{ "name", { { "type", "string" }, { "description", "Part of the object name (case-insensitive)" } } },
					{ "class", { { "type", "string" }, { "description", "Engine class name without prefix, such as \"PlayerController\"" } } },
					{ "subclasses", { { "type", "boolean" }, { "description", "Also match subclasses of class (default false)" } } },
					{ "path", { { "type", "string" }, { "description", "Exact path, such as \"/Script/Engine.Default__Actor\"" } } },
					{ "limit", { { "type", "integer" }, { "minimum", 1 }, { "maximum", maximumResultCount } } },
				},
			},
		},
		[sessionProvider](const Json& arguments) -> McpToolResult
	{
		auto& engine = RequireEngine(sessionProvider());
		const auto loweredName = TextHelpers::Lowercase(arguments.value("name", std::string()));
		const auto className = arguments.value("class", std::string());
		const auto path = arguments.value("path", std::string());
		const bool subclasses = arguments.value("subclasses", false);
		const auto limit = static_cast<size_t>(ResultCount(arguments));

		if (loweredName.empty() && className.empty() && path.empty())
			return { "Give at least one of name, class and path.", true };

		std::vector<std::string> lines;
		size_t matchCount = 0;
		std::unordered_map<uint64_t, bool> classMatches;

		const auto matchesClass = [&](const UObject& object)
		{
			const auto objectClass = object.Class();
			const auto [cached, inserted] = classMatches.try_emplace(objectClass.Address());

			if (inserted)
				cached->second = subclasses ? object.IsA(className) : EngineName::Equals(objectClass.NameString(), className);

			return cached->second;
		};

		engine.ForEachObject([&](const UObject& object)
		{
			const auto objectName = object.NameString();

			if (!loweredName.empty() && !ContainsLowercase(objectName, loweredName))
				return;

			if (!path.empty() && (!EngineName::EndsWith(path, objectName) || !EngineName::Equals(object.PathName(), path)))
				return;

			if (!className.empty() && !matchesClass(object))
				return;

			matchCount++;

			if (lines.size() < limit)
				lines.push_back(std::format("0x{:X} {} {}", object.Address(), object.Class().NameString(), object.PathName()));
		});

		if (lines.empty())
			return { "No object matches." };

		std::string text = std::format("{} of {} matches:\n", lines.size(), matchCount);

		for (const auto& line : lines)
			text += line + "\n";

		return { text };
	},
	});

	server.AddTool({
		"inspect_object",
		"Reads the reflected members of an object or struct in the attached game and shows their current values. "
		"Without type, the object's class is looked up in the dump. Nested structs are expanded up to depth levels.",
		{
			{ "type", "object" },
			{
				"properties",
				{
					{ "address", { { "type", "string" }, { "description", "Address of the object or struct, hex (0x...) or decimal" } } },
					{ "type", { { "type", "string" }, { "description", "C++ name or path of the type at the address (default: the object's class)" } } },
					{ "depth", { { "type", "integer" }, { "minimum", 0 }, { "maximum", maximumInspectDepth }, { "description", "Nested struct levels to expand (default 1)" } } },
				},
			},
			{ "required", Json::array({ "address" }) },
		},
		[sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto context = sessionProvider();
		auto& engine = RequireEngine(context);
		const auto& database = RequireDatabase(context);

		const auto address = ParseAddress(arguments.at("address"));
		const auto depth = std::clamp(arguments.value("depth", defaultInspectDepth), 0, maximumInspectDepth);
		const auto typeName = arguments.value("type", std::string());

		const auto* structure = typeName.empty() ? ObjectStruct(engine, database, address) : FindStructByName(database, typeName);

		if (!structure && typeName.empty())
			return { std::format("The class of the object at 0x{:X} isn't in the dump. Pass type to read it as a known type.", address), true };

		if (!structure)
			return { typeName + " isn't a class or struct in the dump.", true };

		const Live::ValueReader reader(engine, database);
		const auto value = reader.ReadStruct(address, structure, Live::StructLayoutMode::ReflectedFields);

		if (!value)
			return { std::format("Couldn't read {} at 0x{:X}.", structure->cppName, address), true };

		std::string text;

		if (typeName.empty())
			text += std::format("Object {}\n", ObjectText(engine, address));

		text += std::format("{} at 0x{:X}, size 0x{:X}\n", structure->cppName, address, value.GetSize());

		const UObject object(&engine, address);

		AppendFields(text, engine, value, structure->isClass ? &object : nullptr, depth, 1);

		return { text };
	},
	});

	server.AddTool({
		"get_config",
		"Shows the engine config UEDumper uses for the game as TOML: version, features, offsets, name pool and object array layouts, "
		"member offset overrides and the decryption script. Also lists the resolved offset RVAs, every member offset in effect "
		"and the loaded decryption hooks.",
		{ { "type", "object" }, { "properties", Json::object() } },
		[processProvider, sessionProvider](const Json&) -> McpToolResult
	{
		const auto context = sessionProvider();
		const auto& config = RequireConfig(context);
		const Process* process = processProvider();

		std::string text = config.ToToml();

		text += "\n# Resolved offsets\n";

		for (const auto& offset : config.offsets)
		{
			const auto rva = Engine::ResolveRva(config, process, offset.name);

			text += rva ? std::format("# {} = {}\n", offset.name, TextHelpers::OffsetText(offset.module, rva)) : std::format("# {} = not found\n", offset.name);
		}

		auto memberOffsets = context.engine ? context.engine->Offsets() : MemberOffsets::Compute(config);

		if (!context.engine)
			memberOffsets.ApplyOverrides(config.memberOffsetOverrides);

		text += "\n# Member offsets in effect\n";

		memberOffsets.ForEach([&text](const std::string_view className, const std::string_view memberName, const int& offset)
		{ text += offset < 0 ? std::format("# {}.{} = unset\n", className, memberName) : std::format("# {}.{} = 0x{:X}\n", className, memberName, offset); });

		if (!context.engine)
			return { text };

		text += "\n# Engine detection\n# " + context.engine->DetectionSummary() + "\n";

		if (const auto* decryption = context.engine->GetDecryption())
			text += "\n# Loaded decryption hooks: " + Join(decryption->HookNames()) + "\n";

		return { text };
	},
	});

	server.AddTool({
		"scan_pattern",
		"Scans the code of the attached process's main module for an IDA-style byte pattern (\"48 8B 05 ?? ?? ?? ?? 48 85 C0\") "
		"and returns the first match. With relative true it also follows the RIP-relative operand, for example to find a global "
		"such as GWorld from the instruction that loads it.",
		{
			{ "type", "object" },
			{
				"properties",
				{
					{ "pattern", { { "type", "string" }, { "description", "Hex bytes separated by spaces, ?? or ? for wildcards" } } },
					{ "relative", { { "type", "boolean" }, { "description", "Follow the RIP-relative displacement of the match (default false)" } } },
					{ "displacement_offset", { { "type", "integer" }, { "minimum", 0 }, { "description", "Offset of the 4-byte displacement in the instruction (default 3)" } } },
					{ "instruction_size", { { "type", "integer" }, { "minimum", 1 }, { "description", "Size of the instruction (default 7)" } } },
				},
			},
			{ "required", Json::array({ "pattern" }) },
		},
		[processProvider](const Json& arguments) -> McpToolResult
	{
		const auto& process = RequireProcess(processProvider);
		const auto patternText = arguments.at("pattern").get<std::string>();

		const auto pattern = BytePattern::Parse(patternText);

		if (!pattern)
			return { "\"" + patternText + "\" isn't a byte pattern. Use hex bytes and ?? wildcards, such as \"48 8B 05 ?? ?? ?? ??\".", true };

		const PatternScanner scanner(process);
		const auto match = scanner.Find(*pattern);

		if (!match)
			return { "The pattern doesn't match in the main module's code." };

		const auto imageBase = process.MainModule().baseAddress;

		Json result = {
			{ "match", std::format("0x{:X}", *match) },
			{ "matchRva", std::format("0x{:X}", *match - imageBase) },
		};

		if (arguments.value("relative", false))
		{
			const auto target = scanner.FollowRelative(*match, arguments.value("displacement_offset", 3), arguments.value("instruction_size", 7));

			if (!target)
				return { std::format("The match at 0x{:X} has no readable displacement.", *match), true };

			result["target"] = std::format("0x{:X}", *target);
			result["targetRva"] = std::format("0x{:X}", *target - imageBase);
		}

		return { result.dump(2) };
	},
	});

	server.AddTool({
		"generate",
		"Writes outputs from the current dump into the project folder: sdk (external SDK headers), internal_sdk (DLL SDK with "
		"callable functions), mdk (memory development kit for external tools), dumpspace (Dumpspace JSON files), ida_mappings "
		"(IDAMappings/mappings.idmap for IDA; vtables only with the game attached), names "
		"(FNames.txt), objects (GObjects.txt: index, address and full name of every object) and vtables (VTables.txt: vtable RVA "
		"of every class, from its default object); objects and vtables need the running game. "
		"The asserts and comments in the SDK and MDK follow the SDK and MDK settings in UEDumper. Runs to completion before returning; UEDumper's window doesn't respond meanwhile.",
		{
			{ "type", "object" },
			{
				"properties",
				{
					{ "outputs", { { "type", "array" }, { "items", { { "type", "string" }, { "enum", generateOutputs } } }, { "minItems", 1 }, { "description", "Outputs to write" } } },
					{ "language", { { "type", "string" }, { "enum", languageKeys }, { "description", "Language of sdk and mdk (default cpp); internal_sdk is always C++. Each language gets its own folder, like MDK-Rust" } } },
				},
			},
			{ "required", Json::array({ "outputs" }) },
		},
		[sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto context = sessionProvider();
		const auto& database = RequireDatabase(context);
		const auto outputs = arguments.at("outputs").get<std::vector<std::string>>();

		if (outputs.empty())
			return { "Pick at least one output.", true };

		for (const auto& output : outputs)
		{
			if (std::ranges::find(generateOutputs, output) == generateOutputs.end())
				return { "Unknown output \"" + output + "\". Use " + Join(generateOutputs) + ".", true };
		}

		const auto language = Languages::FromKey(arguments.value("language", std::string(Languages::Get(Language::Cpp).key)));

		if (!language)
			return { "Unknown language. Use " + Join(languageKeys) + ".", true };

		std::string text;
		bool failed = false;

		for (const auto& output : outputs)
		{
			DumpProgress progress;

			const auto written = GenerateOutput(output, *language, context, database, progress);

			if (!written)
			{
				text += std::format("{}: {}\n", output, written.error());
				failed = true;
				continue;
			}

			text += std::format("{}: wrote {}\n", output, written->string());
		}

		return { text, failed };
	},
	});

	server.AddTool({
		"list_dumpspace_configs",
		"Lists the UEDumper engine configs other users uploaded to Dumpspace with their dumps: game, platform, uploader and whether a "
		"decryption script comes with it. download_dumpspace_config saves one.",
		{
			{ "type", "object" },
			{ "properties", { { "filter", { { "type", "string" }, { "description", "Part of the game name (case-insensitive)" } } } } },
		},
		[sessionProvider](const Json& arguments) -> McpToolResult
	{
		if (!sessionProvider().allowsConfigDownloads)
			return { std::string(downloadsOff), true };

		const auto entries = DumpspaceConfigs::List();
		if (!entries)
			return { entries.error(), true };

		const auto filter = TextHelpers::Lowercase(arguments.value("filter", std::string()));

		std::string text;

		for (const auto& entry : *entries)
		{
			if (!filter.empty() && !ContainsLowercase(entry.gameName, filter))
				continue;

			text += std::format("{} | {} | {} | {}{}\n", entry.gameName, entry.platform, entry.engine, entry.uploader, entry.hasDecryption ? " | decryption script" : "");
		}

		return { text.empty() ? "No config matches." : text };
	},
	});

	server.AddTool({
		"find_offsets",
		"Searches the attached game for GNames, GObjects, GWorld, GEngine, ProcessEvent and DrawTransition, the way a dump does when the config leaves them empty, and "
		"compares them with the engine config. GWorld and GEngine need the engine set up, so they take a few seconds. With save true the found offsets are "
		"written into Configs/<executable>.toml and UEDumper loads it.",
		{
			{ "type", "object" },
			{ "properties", { { "save", { { "type", "boolean" }, { "description", "Write the found offsets into the engine config (default false)" } } } } },
		},
		[processProvider, sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto& process = RequireProcess(processProvider);

		const auto context = sessionProvider();
		if (context.busy)
			return { "UEDumper is busy with a dump or an export. Try again when it finishes.", true };

		const auto config = context.config ? *context.config : EngineConfig::Default(EngineVersion::UE4_27);

		auto decryption = DecryptionScript::Load(config, context.configDirectory, processProvider);
		if (!decryption)
			return { decryption.error(), true };

		const auto search = OffsetFinder::FindAll(process, config, *decryption);

		std::string text;

		for (const auto& found : search.found)
		{
			const auto* configured = config.FindOffset(found.name);
			const std::string configuredModule = configured ? configured->module : std::string();
			const uint64_t configuredRva = Engine::ResolveRva(config, &process, found.name);
			const bool matches = configuredRva == found.rva && TextHelpers::EqualsIgnoreCase(configuredModule, found.module);

			const std::string comparison = matches ? "matches the config" : configuredRva ? std::format("the config has {}", TextHelpers::OffsetText(configuredModule, configuredRva)) : "not in the config";

			text += std::format("{} {} ({}; {})\n", found.name, TextHelpers::OffsetText(found.module, found.rva), found.method, comparison);
		}

		for (const auto& failure : search.failures)
			text += failure + "\n";

		if (!arguments.value("save", false) || search.found.empty())
			return { text };

		auto savedConfig = config;

		for (const auto& found : search.found)
			OffsetFinder::Apply(savedConfig, found);

		const auto configPath = context.configDirectory / (std::filesystem::path(process.Name()).stem().string() + ".toml");

		if (!savedConfig.Save(configPath))
			return { text + "Couldn't write " + configPath.string(), true };

		if (context.reloadConfig)
			context.reloadConfig();

		return { text + "Saved " + configPath.string() };
	},
	});

	server.AddTool({
		"download_dumpspace_config",
		"Downloads a game's engine config (and decryption script) from Dumpspace and saves it as Configs/<executable>.toml, the script "
		"where the config points. It's named after the attached game unless executable is given; for the attached game, UEDumper "
		"loads it right away. With preview true the files are returned instead of saved.",
		{
			{ "type", "object" },
			{
				"properties",
				{
					{ "game", { { "type", "string" }, { "description", "Game name as list_dumpspace_configs shows it; a unique part works too" } } },
					{ "platform", { { "type", "string" }, { "description", "Platform, when the game has configs for several (Steam, Epic, ...)" } } },
					{ "executable", { { "type", "string" }, { "description", "Executable to name the config after, such as Discovery-d.exe (default: the attached game)" } } },
					{ "preview", { { "type", "boolean" }, { "description", "Return the files without saving them (default false)" } } },
				},
			},
			{ "required", Json::array({ "game" }) },
		},
		[processProvider, sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto context = sessionProvider();
		if (context.busy)
			return { "UEDumper is busy with a dump or an export. Try again when it finishes.", true };

		if (!context.allowsConfigDownloads)
			return { std::string(downloadsOff), true };

		const bool preview = arguments.value("preview", false);
		const Process* process = processProvider();

		auto executable = arguments.value("executable", std::string());

		if (executable.empty() && process)
			executable = process->Name();

		if (executable.empty() && !preview)
			return { "No game is attached. Attach to it first or pass executable.", true };

		const auto entries = DumpspaceConfigs::List();
		if (!entries)
			return { entries.error(), true };

		const auto entry = DumpspaceConfigs::Find(*entries, arguments.at("game").get<std::string>(), arguments.value("platform", std::string()));
		if (!entry)
			return { entry.error(), true };

		const auto files = DumpspaceConfigs::Download(*entry);
		if (!files)
			return { files.error(), true };

		if (preview)
		{
			auto text = std::format("{} ({}) UEDumper.toml:\n{}\n", entry->gameName, entry->platform, files->config);

			if (!files->decryption.empty())
				text += std::format("\nUEDumper.lua:\n{}\n", files->decryption);

			return { text };
		}

		const auto executableStem = std::filesystem::path(executable).stem().string();

		const auto installed = DumpspaceConfigs::Install(*files, context.configDirectory, executableStem);
		if (!installed)
			return { installed.error(), true };

		const bool isAttachedGame = process && std::filesystem::path(process->Name()).stem().string() == executableStem;

		if (isAttachedGame && context.reloadConfig)
			context.reloadConfig();

		return { std::format(
			"Saved the Dumpspace config of {} ({}) as {}{}{}", entry->gameName, entry->platform, installed->string(), files->decryption.empty() ? "" : ", with its decryption script", isAttachedGame ? ". UEDumper loaded it." : ".") };
	},
	});

	server.AddTool({
		"check_decryption",
		"Translates the decryption script from the engine config to C++, the way the MDK and internal SDK exports do, and reports "
		"the hooks it defines or the first line that can't be translated. With source true it returns the generated C++ too.",
		{
			{ "type", "object" },
			{ "properties", { { "source", { { "type", "boolean" }, { "description", "Include the generated C++ (default false)" } } } } },
		},
		[sessionProvider](const Json& arguments) -> McpToolResult
	{
		const auto context = sessionProvider();
		const auto& config = RequireConfig(context);

		if (config.decryptionScript.empty())
			return { "The engine config has no decryption script." };

		const auto code = DecryptionExporter::TranslateForConfig(config, context.configDirectory);

		if (!code)
			return { code.error(), true };

		std::string text = std::format("{} translates to C++.\nTranslated hooks: {}\n", config.decryptionScript, Join(code->hooks));

		if (context.engine && context.engine->GetDecryption())
			text += "Hooks loaded in UEDumper: " + Join(context.engine->GetDecryption()->HookNames()) + "\n";

		if (arguments.value("source", false))
			text += "\n" + code->source;

		return { text };
	},
	});
}
