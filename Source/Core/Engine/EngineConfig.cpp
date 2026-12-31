#include "Core/Engine/EngineConfig.hpp"

#include "Core/Base/Logger.hpp"

#include <toml++/toml.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <sstream>
#include <system_error>

namespace
{
	toml::value<int64_t> HexValue(const int64_t value)
	{
		toml::value<int64_t> node(value);
		node.flags(toml::value_flags::format_as_hexadecimal);

		return node;
	}

	template <typename T>
	void ReadValue(const toml::node_view<const toml::node> node, T& target)
	{
		if (const auto value = node.value<T>())
			target = *value;
	}

	std::expected<OffsetLocation, std::string> ReadOffset(const std::string& name, const toml::table& table)
	{
		OffsetLocation offset;
		offset.name = name;

		offset.module = table["Module"].value_or(std::string());
		offset.rva = table["Rva"].value_or(uint64_t{ 0 });
		offset.signature = table["Signature"].value_or(std::string());
		offset.displacementOffset = table["DisplacementOffset"].value_or(offset.displacementOffset);
		offset.instructionSize = table["InstructionSize"].value_or(offset.instructionSize);
		offset.add = table["Add"].value_or(int64_t{ 0 });
		offset.sub = table["Sub"].value_or(int64_t{ 0 });
		offset.ignored = table["Ignore"].value_or(false);

		const auto resolve = table["Resolve"].value_or(std::string("relative"));

		if (resolve == "relative")
			offset.resolve = OffsetResolve::Relative;
		else if (resolve == "direct")
			offset.resolve = OffsetResolve::Direct;
		else
			return std::unexpected(std::format("Offsets.{}.Resolve has to be \"relative\" or \"direct\", not \"{}\"", name, resolve));

		return offset;
	}
}

EngineConfig EngineConfig::Default(const EngineVersion version)
{
	EngineConfig config;
	config.version = version;
	config.features.fieldProperties = version >= EngineVersion::UE4_25;
	config.namePool = NamePoolLayout::Default(version, config.features.casePreservingName);
	config.objectArray = ObjectArrayLayout::Default(version, config.features.stats);

	return config;
}

namespace
{
	std::string DescribeParseError(const toml::parse_error& error)
	{
		const auto& position = error.source().begin;

		return std::format("line {}, column {}: {}", position.line, position.column, error.description());
	}

	std::expected<void, std::string> LoadNames(EngineConfig& config, const std::filesystem::path& configDirectory)
	{
		const std::filesystem::path mapSetting(config.nameMap);
		const auto mapPath = mapSetting.is_absolute() ? mapSetting : configDirectory / mapSetting;

		std::error_code errorCode;

		if (std::filesystem::status(mapPath, errorCode).type() == std::filesystem::file_type::not_found)
		{
			Logger::Log(LogLevel::Warning, "CONFIG", "The name map %s doesn't exist, so obfuscated names stay as they are", mapPath.string().c_str());
			return {};
		}

		auto names = NameMapFile::Load(mapPath);
		if (!names)
			return std::unexpected(names.error());

		config.nameMapEntries = std::make_shared<const NameMap>(std::move(*names));

		return {};
	}

	std::expected<void, std::string> MergeTable(toml::table& target, const toml::table& changes, const std::string& section)
	{
		constexpr std::array<std::string_view, 3> optionalEngineKeys{ "DetectedVersion", "BaseLayout", "DetectionDone" };
		constexpr std::array<std::string_view, 2> optionalSections{ "Decryption", "Names" };

		const bool hasFixedKeys = section == "Engine" || section == "NamePool" || section == "ObjectArray";

		for (const auto& [key, node] : changes)
		{
			const std::string name(key.str());
			const auto path = section.empty() ? name : section + "." + name;
			auto* existing = target.get(name);

			if (section.empty() && !node.is_table())
				return std::unexpected(std::format("{} has to be inside a section such as [NamePool]", name));

			if (section.empty() && !existing && !std::ranges::contains(optionalSections, name) && name != "FoundMemberOffsets")
				return std::unexpected(std::format("[{}] isn't a section of the engine config", name));

			if (hasFixedKeys && !existing && !(section == "Engine" && std::ranges::contains(optionalEngineKeys, name)))
				return std::unexpected(std::format("{} isn't a key of the engine config", path));

			if (existing && existing->type() != node.type())
				return std::unexpected(std::format("{} has the wrong type of value", path));

			if (section.empty() && existing && node.is_table())
			{
				const auto merged = MergeTable(*existing->as_table(), *node.as_table(), name);
				if (!merged)
					return merged;

				continue;
			}

			target.insert_or_assign(name, node);
		}

		return {};
	}

	std::expected<EngineConfig, std::string> ConfigFromTable(const toml::table& table)
	{
		const auto engine = table["Engine"];

		const auto versionText = engine["Version"].value_or(std::string("Auto"));
		const bool autoVersion = versionText == "Auto";
		const bool hasBaseLayout = autoVersion && !engine["DetectedVersion"] && engine["BaseLayout"];
		const auto versionKey = hasBaseLayout ? "BaseLayout" : "DetectedVersion";
		const auto version = ParseEngineVersion(autoVersion ? engine[versionKey].value_or(std::string("4.27")) : versionText);

		if (!version)
			return std::unexpected(std::format("Engine.Version \"{}\" has to be \"Auto\" or a supported version (4.0 to 6.0)", versionText));

		EngineConfig config;
		config.autoVersion = autoVersion;
		config.versionFound = !hasBaseLayout;
		config.detectionDone = autoVersion && engine["DetectionDone"].value_or(false);
		config.version = *version;

		const auto abi = engine["Abi"].value_or(std::string("msvc"));

		if (abi == "msvc")
			config.abi = CompilerAbi::Msvc;
		else if (abi == "itanium")
			config.abi = CompilerAbi::Itanium;
		else
			return std::unexpected(std::format("Engine.Abi has to be \"msvc\" or \"itanium\", not \"{}\"", abi));

		auto& features = config.features;
		features.fieldProperties = config.version >= EngineVersion::UE4_25;

		ReadValue(engine["FieldProperties"], features.fieldProperties);
		ReadValue(engine["CasePreservingName"], features.casePreservingName);
		ReadValue(engine["OutlineNumber"], features.outlineNumber);
		ReadValue(engine["FastIsChildOf"], features.fastIsChildOf);
		ReadValue(engine["EditorOnlyData"], features.editorOnlyData);
		ReadValue(engine["EventGraphFastCalls"], features.eventGraphFastCalls);
		ReadValue(engine["LiveCoding"], features.liveCoding);
		ReadValue(engine["Stats"], features.stats);
		ReadValue(engine["ShortPropertySizes"], features.shortPropertySizes);
		ReadValue(engine["ProcessEventIndex"], config.processEventIndex);
		ReadValue(engine["DrawTransitionIndex"], config.drawTransitionIndex);

		if (const auto* offsets = table["Offsets"].as_table())
		{
			for (const auto& [key, node] : *offsets)
			{
				const auto* offsetTable = node.as_table();
				if (!offsetTable)
					return std::unexpected(std::format("Offsets.{} has to be a table", key.str()));

				auto offset = ReadOffset(std::string(key.str()), *offsetTable);
				if (!offset)
					return std::unexpected(offset.error());

				config.offsets.push_back(std::move(*offset));
			}
		}

		config.namePool = NamePoolLayout::Default(config.version, features.casePreservingName);

		const auto namePool = table["NamePool"];
		ReadValue(namePool["AutoDetect"], config.detectNamePool);

		if (const auto kindText = namePool["Kind"].value<std::string>())
		{
			const auto kind = ParseNamePoolKind(*kindText);
			if (!kind)
				return std::unexpected(std::format("NamePool.Kind has to be \"pool\", \"legacy-flat\", \"legacy-chunked\", \"legacy-chunk-table\" or \"legacy-offsets\", not \"{}\"", *kindText));

			config.namePool.kind = *kind;
		}

		ReadValue(namePool["BlocksOffset"], config.namePool.blocksOffset);
		ReadValue(namePool["EntryHeaderOffset"], config.namePool.entryHeaderOffset);
		ReadValue(namePool["LengthShift"], config.namePool.lengthShift);
		ReadValue(namePool["EntryStride"], config.namePool.entryStride);
		ReadValue(namePool["BlockBits"], config.namePool.blockBits);
		ReadValue(namePool["LegacyChunksOffset"], config.namePool.legacyChunksOffset);
		ReadValue(namePool["LegacyNameOffset"], config.namePool.legacyNameOffset);
		ReadValue(namePool["LegacyHardcodedNames"], config.namePool.legacyHardcodedNames);

		config.objectArray = ObjectArrayLayout::Default(config.version, features.stats);

		const auto objectArray = table["ObjectArray"];
		ReadValue(objectArray["AutoDetect"], config.detectObjectArray);
		ReadValue(objectArray["Chunked"], config.objectArray.chunked);
		ReadValue(objectArray["InlineChunks"], config.objectArray.inlineChunks);
		ReadValue(objectArray["ObjectsOffset"], config.objectArray.objectsOffset);
		ReadValue(objectArray["MaxElementsOffset"], config.objectArray.maxElementsOffset);
		ReadValue(objectArray["NumElementsOffset"], config.objectArray.numElementsOffset);
		ReadValue(objectArray["MaxChunksOffset"], config.objectArray.maxChunksOffset);
		ReadValue(objectArray["NumChunksOffset"], config.objectArray.numChunksOffset);
		ReadValue(objectArray["ElementsPerChunk"], config.objectArray.elementsPerChunk);
		ReadValue(objectArray["ItemStride"], config.objectArray.itemStride);
		ReadValue(objectArray["ObjectPointerOffset"], config.objectArray.objectPointerOffset);
		ReadValue(objectArray["PackedItems"], config.objectArray.packedItems);
		ReadValue(objectArray["ChunkPadding"], config.objectArray.chunkPadding);
		ReadValue(objectArray["PointerXorKey"], config.objectArray.pointerXorKey);

		if (const auto* overrides = table["MemberOffsets"].as_table())
		{
			for (const auto& [key, node] : *overrides)
			{
				const auto value = node.value<int>();
				if (!value)
					return std::unexpected(std::format("MemberOffsets.\"{}\" has to be a number", key.str()));

				config.memberOffsetOverrides[std::string(key.str())] = *value;
			}
		}

		for (const std::string_view sectionName : { "MeasuredMemberOffsets", "FoundMemberOffsets" })
		{
			const auto* found = table[sectionName].as_table();
			if (!found)
				continue;

			for (const auto& [key, node] : *found)
			{
				const auto value = node.value<int>();
				if (!value)
					return std::unexpected(std::format("{}.\"{}\" has to be a number", sectionName, key.str()));

				config.measuredMemberOffsets[std::string(key.str())] = *value;
			}
		}

		ReadValue(table["Decryption"]["Script"], config.decryptionScript);
		ReadValue(table["Names"]["Map"], config.nameMap);

		return config;
	}
}

std::expected<EngineConfig, std::string> EngineConfig::Load(const std::filesystem::path& path)
{
	const auto parsed = toml::parse_file(path.string());

	if (!parsed)
		return std::unexpected(std::format("{} {}", path.string(), DescribeParseError(parsed.error())));

	auto config = ConfigFromTable(parsed.table());
	if (!config || config->nameMap.empty())
		return config;

	const auto loadedNames = LoadNames(*config, path.parent_path());
	if (!loadedNames)
		return std::unexpected(loadedNames.error());

	return config;
}

std::expected<EngineConfig, std::string> EngineConfig::FromToml(const std::string_view text)
{
	const auto parsed = toml::parse(text);

	if (!parsed)
		return std::unexpected(DescribeParseError(parsed.error()));

	return ConfigFromTable(parsed.table());
}

std::string EngineConfig::ToToml() const
{
	toml::table engine{
		{ "Version", autoVersion ? std::string("Auto") : std::string(EngineVersionName(version)) },
		{ "Abi", abi == CompilerAbi::Msvc ? "msvc" : "itanium" },
		{ "CasePreservingName", features.casePreservingName },
		{ "OutlineNumber", features.outlineNumber },
		{ "FastIsChildOf", features.fastIsChildOf },
		{ "EditorOnlyData", features.editorOnlyData },
		{ "EventGraphFastCalls", features.eventGraphFastCalls },
		{ "LiveCoding", features.liveCoding },
		{ "Stats", features.stats },
		{ "ShortPropertySizes", features.shortPropertySizes },
		{ "FieldProperties", features.fieldProperties },
		{ "ProcessEventIndex", processEventIndex },
		{ "DrawTransitionIndex", drawTransitionIndex },
	};

	if (autoVersion)
	{
		engine.insert(versionFound ? "DetectedVersion" : "BaseLayout", std::string(EngineVersionName(version)));
		engine.insert("DetectionDone", detectionDone);
	}

	toml::table offsetTables;

	for (const auto& offset : offsets)
	{
		toml::table offsetTable;

		if (!offset.module.empty())
			offsetTable.insert("Module", offset.module);

		if (offset.rva)
			offsetTable.insert("Rva", HexValue(static_cast<int64_t>(offset.rva)));

		if (!offset.signature.empty())
		{
			offsetTable.insert("Signature", offset.signature);
			offsetTable.insert("Resolve", offset.resolve == OffsetResolve::Relative ? "relative" : "direct");
			offsetTable.insert("DisplacementOffset", offset.displacementOffset);
			offsetTable.insert("InstructionSize", offset.instructionSize);

			if (offset.add)
				offsetTable.insert("Add", HexValue(offset.add));

			if (offset.sub)
				offsetTable.insert("Sub", HexValue(offset.sub));
		}

		if (offset.ignored)
			offsetTable.insert("Ignore", true);

		offsetTables.insert(offset.name, std::move(offsetTable));
	}

	toml::table namePoolTable{
		{ "AutoDetect", detectNamePool },
		{ "Kind", std::string(NamePoolKindName(namePool.kind)) },
		{ "BlocksOffset", HexValue(namePool.blocksOffset) },
		{ "EntryHeaderOffset", HexValue(namePool.entryHeaderOffset) },
		{ "LengthShift", namePool.lengthShift },
		{ "EntryStride", namePool.entryStride },
		{ "BlockBits", namePool.blockBits },
		{ "LegacyChunksOffset", HexValue(namePool.legacyChunksOffset) },
		{ "LegacyNameOffset", HexValue(namePool.legacyNameOffset) },
		{ "LegacyHardcodedNames", namePool.legacyHardcodedNames },
	};

	toml::table objectArrayTable{
		{ "AutoDetect", detectObjectArray },
		{ "Chunked", objectArray.chunked },
		{ "InlineChunks", objectArray.inlineChunks },
		{ "ObjectsOffset", HexValue(objectArray.objectsOffset) },
		{ "MaxElementsOffset", HexValue(objectArray.maxElementsOffset) },
		{ "NumElementsOffset", HexValue(objectArray.numElementsOffset) },
		{ "MaxChunksOffset", HexValue(objectArray.maxChunksOffset) },
		{ "NumChunksOffset", HexValue(objectArray.numChunksOffset) },
		{ "ElementsPerChunk", HexValue(objectArray.elementsPerChunk) },
		{ "ItemStride", objectArray.itemStride },
		{ "ObjectPointerOffset", HexValue(objectArray.objectPointerOffset) },
		{ "PackedItems", objectArray.packedItems },
		{ "ChunkPadding", HexValue(static_cast<int64_t>(objectArray.chunkPadding)) },
		{ "PointerXorKey", HexValue(static_cast<int64_t>(objectArray.pointerXorKey)) },
	};

	toml::table overrideTable;

	for (const auto& [memberPath, value] : memberOffsetOverrides)
		overrideTable.insert(memberPath, HexValue(value));

	toml::table measuredTable;

	for (const auto& [memberPath, value] : measuredMemberOffsets)
		measuredTable.insert(memberPath, HexValue(value));

	toml::table document{
		{ "Engine", std::move(engine) },
		{ "Offsets", std::move(offsetTables) },
		{ "NamePool", std::move(namePoolTable) },
		{ "ObjectArray", std::move(objectArrayTable) },
		{ "MemberOffsets", std::move(overrideTable) },
	};

	if (!measuredMemberOffsets.empty())
		document.insert("FoundMemberOffsets", std::move(measuredTable));

	if (!decryptionScript.empty())
		document.insert("Decryption", toml::table{ { "Script", decryptionScript } });

	if (!nameMap.empty())
		document.insert("Names", toml::table{ { "Map", nameMap } });

	std::ostringstream stream;
	stream << document << '\n';

	return stream.str();
}

std::expected<EngineConfig, std::string> EngineConfig::WithChanges(const std::string_view text, const std::filesystem::path& configDirectory) const
{
	const auto changes = toml::parse(text);
	if (!changes)
		return std::unexpected(DescribeParseError(changes.error()));

	const auto currentText = ToToml();
	const auto current = toml::parse(currentText);
	if (!current)
		return std::unexpected(DescribeParseError(current.error()));

	auto merged = current.table();
	const auto mergeResult = MergeTable(merged, changes.table(), "");
	if (!mergeResult)
		return std::unexpected(mergeResult.error());

	const auto versionChange = changes.table()["Engine"]["Version"].value<std::string>();
	const auto namesChange = changes.table()["Engine"]["CasePreservingName"].value<bool>();
	const bool versionChanged = versionChange && *versionChange != "Auto" && *versionChange != EngineVersionName(version);

	if (versionChanged)
	{
		toml::table layout{
			{ "Offsets", merged["Offsets"].ref<toml::table>() },
			{ "MemberOffsets", merged["MemberOffsets"].ref<toml::table>() },
			{ "Engine", toml::table{} },
			{ "NamePool", toml::table{ { "AutoDetect", detectNamePool } } },
			{ "ObjectArray", toml::table{ { "AutoDetect", detectObjectArray }, { "PointerXorKey", static_cast<int64_t>(objectArray.pointerXorKey) } } },
		};

		for (const std::string_view section : { "Engine", "NamePool", "ObjectArray" })
		{
			const auto* changedSection = changes.table()[section].as_table();
			if (!changedSection)
				continue;

			for (const auto& [key, node] : *changedSection)
				layout[section].as_table()->insert_or_assign(key, node);
		}

		for (const std::string_view section : { "Decryption", "Names" })
		{
			if (const auto* kept = merged[section].as_table())
				layout.insert_or_assign(section, *kept);
		}

		merged = std::move(layout);
	}
	else if (namesChange && *namesChange != features.casePreservingName && !changes.table()["NamePool"]["EntryStride"])
	{
		merged["NamePool"].as_table()->erase("EntryStride");
	}

	if (versionChange && *versionChange == "Auto" && !autoVersion)
		merged["Engine"].as_table()->insert_or_assign("BaseLayout", std::string(EngineVersionName(version)));

	auto config = ConfigFromTable(merged);
	if (!config)
		return config;

	config->nameMapEntries = nameMapEntries;

	if (config->nameMap == nameMap)
		return config;

	config->nameMapEntries.reset();

	const auto loadedNames = LoadNames(*config, configDirectory);
	if (!loadedNames)
		return std::unexpected(loadedNames.error());

	return config;
}

bool EngineConfig::Save(const std::filesystem::path& path) const
{
	std::ofstream file(path);
	if (!file)
		return false;

	file << ToToml();

	return static_cast<bool>(file);
}

const OffsetLocation* EngineConfig::FindOffset(const std::string& name) const
{
	for (const auto& offset : offsets)
	{
		if (offset.name == name)
			return &offset;
	}

	return nullptr;
}

void EngineConfig::SetOffsetRva(const std::string& name, const uint64_t rva, const std::string& module)
{
	const auto existing = std::ranges::find(offsets, name, &OffsetLocation::name);

	if (existing != offsets.end())
	{
		*existing = OffsetLocation{ .name = name, .module = module, .rva = rva };
		return;
	}

	offsets.push_back({ .name = name, .module = module, .rva = rva });
}

bool EngineConfig::IsOffsetIgnored(const std::string& name) const
{
	const auto* offset = FindOffset(name);

	return offset && offset->ignored;
}
