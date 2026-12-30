#include "Core/Project/ProjectFile.hpp"

#include "Core/Base/Logger.hpp"
#include "Core/Dump/TypeResolver.hpp"

#include <AES/AES.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cstring>
#include <fstream>
#include <memory>
#include <string_view>
#include <vector>

using nlohmann::json;

namespace
{
	constexpr std::string_view encryptionKey = "UEDumper secret!";
	constexpr std::string_view projectPrefix = "{\"EngineConfig\"";
	constexpr size_t blockSize = 16;
	constexpr size_t minimumFileSize = 100;
	constexpr size_t encryptionSliceSize = 1 << 20;

	constexpr int64_t saveProgressTotal = 1000;
	constexpr int64_t namesProgressEnd = 40;
	constexpr int64_t packagesProgressEnd = 340;
	constexpr int64_t serializeProgressEnd = 480;

	std::unique_ptr<unsigned char[]> Transform(const unsigned char* data, const size_t size, const bool encrypt)
	{
		AES aes(AESKeyLength::AES_128);

		const auto* key = reinterpret_cast<const unsigned char*>(encryptionKey.data());
		const auto length = static_cast<unsigned int>(size);

		return std::unique_ptr<unsigned char[]>(encrypt ? aes.EncryptECB(data, length, key) : aes.DecryptECB(data, length, key));
	}

	json FieldTypeToJson(const Reflection::FieldType& type)
	{
		json subTypes = json::array();

		for (const auto& subType : type.subTypes)
			subTypes.push_back(FieldTypeToJson(subType));

		return {
			{ "c", type.clickable },
			{ "p", static_cast<int>(type.kind) },
			{ "n", type.name },
			{ "s", std::move(subTypes) },
			{ "sz", type.size },
			{ "al", type.alignment },
			{ "rf", type.isReference },
		};
	}

	Reflection::FieldType FieldTypeFromJson(const json& object)
	{
		Reflection::FieldType type;
		type.clickable = object.at("c").get<bool>();
		type.kind = static_cast<PropertyKind>(object.at("p").get<int>());
		type.name = object.at("n").get<std::string>();

		if (const auto subTypes = object.find("s"); subTypes != object.end() && subTypes->is_array())
		{
			for (const auto& subType : *subTypes)
				type.subTypes.push_back(FieldTypeFromJson(subType));
		}

		type.size = object.value("sz", 0);
		type.alignment = object.value("al", 0);
		type.isReference = object.value("rf", false);

		return type;
	}

	json MemberToJson(const Reflection::Member& member)
	{
		return {
			{ "t", FieldTypeToJson(member.type) },
			{ "n", member.name },
			{ "o", member.offset },
			{ "s", member.size },
			{ "d", member.arrayDim },
			{ "m", member.missed },
			{ "i", member.isBit },
			{ "b", member.bitOffset },
			{ "u", member.userEdited },
		};
	}

	Reflection::Member MemberFromJson(const json& object)
	{
		Reflection::Member member;
		member.type = FieldTypeFromJson(object.at("t"));
		member.name = object.at("n").get<std::string>();
		member.offset = object.at("o").get<int>();
		member.size = object.at("s").get<int>();
		member.arrayDim = object.at("d").get<int>();
		member.missed = object.at("m").get<bool>();
		member.isBit = object.at("i").get<bool>();
		member.bitOffset = object.at("b").get<int>();
		member.userEdited = object.at("u").get<bool>();

		TypeResolver::WriteWidePointerAsBytes(member);

		return member;
	}

	json FunctionToJson(const Reflection::Function& function)
	{
		json parameters = json::array();

		for (const auto& parameter : function.parameters)
			parameters.push_back(json::array({ FieldTypeToJson(parameter.type), parameter.name, parameter.propertyFlags, parameter.arrayDim, parameter.offset, parameter.size }));

		json object{
			{ "m", function.memoryAddress },
			{ "r", FieldTypeToJson(function.returnType) },
			{ "p", std::move(parameters) },
			{ "fn", function.fullName },
			{ "c", function.cppName },
			{ "ff", function.functionFlags },
			{ "b", function.binaryOffset },
			{ "fl", function.flags },
			{ "ps", function.parmsSize },
			{ "ro", function.returnOffset },
			{ "rs", function.returnSize },
		};

		if (function.customExecOffset != 0)
			object["ce"] = json::array({ function.customExecClass, function.customExecOffset });

		return object;
	}

	Reflection::Function FunctionFromJson(const json& object)
	{
		Reflection::Function function;
		function.memoryAddress = object.at("m").get<uint64_t>();
		function.returnType = FieldTypeFromJson(object.at("r"));

		for (const auto& parameter : object.at("p"))
		{
			auto& added = function.parameters.emplace_back(FieldTypeFromJson(parameter.at(0)), parameter.at(1).get<std::string>(), parameter.at(2).get<uint64_t>(), parameter.at(3).get<int>());

			if (parameter.size() > 5)
			{
				added.offset = parameter.at(4).get<int>();
				added.size = parameter.at(5).get<int>();
			}
		}

		function.fullName = object.at("fn").get<std::string>();
		function.cppName = object.at("c").get<std::string>();
		function.functionFlags = object.at("ff").get<std::string>();
		function.binaryOffset = object.at("b").get<uint64_t>();
		function.flags = object.value("fl", uint32_t{ 0 });
		function.parmsSize = object.value("ps", 0);
		function.returnOffset = object.value("ro", -1);
		function.returnSize = object.value("rs", 0);

		if (const auto customExec = object.find("ce"); customExec != object.end() && customExec->is_array())
		{
			function.customExecClass = customExec->at(0).get<std::string>();
			function.customExecOffset = customExec->at(1).get<uint64_t>();
		}

		return function;
	}

	json StructToJson(const Reflection::Struct& structure)
	{
		json members = json::array();

		for (const auto& member : structure.definedMembers)
			members.push_back(MemberToJson(member));

		json functions = json::array();

		for (const auto& function : structure.functions)
			functions.push_back(FunctionToJson(function));

		return {
			{ "ic", structure.isClass },
			{ "ma", structure.memoryAddress },
			{ "fn", structure.fullName },
			{ "c", structure.cppName },
			{ "spn", structure.superNames },
			{ "in", structure.inherited },
			{ "sz", structure.size },
			{ "msz", structure.maxSize },
			{ "nfs", structure.noFixedSize },
			{ "mal", structure.minAlignment },
			{ "uc", structure.unknownCount },
			{ "m", std::move(members) },
			{ "f", std::move(functions) },
		};
	}

	Reflection::Struct StructFromJson(const json& object)
	{
		Reflection::Struct structure;
		structure.isClass = object.at("ic").get<bool>();
		structure.memoryAddress = object.at("ma").get<uint64_t>();
		structure.fullName = object.at("fn").get<std::string>();
		structure.cppName = object.at("c").get<std::string>();
		structure.superNames = object.at("spn").get<std::vector<std::string>>();
		structure.inherited = object.at("in").get<bool>();
		structure.size = object.at("sz").get<int>();
		structure.maxSize = object.at("msz").get<int>();
		structure.noFixedSize = object.value("nfs", false);
		structure.minAlignment = object.value("mal", 0);
		structure.unknownCount = object.at("uc").get<int>();

		for (const auto& member : object.at("m"))
			structure.definedMembers.push_back(MemberFromJson(member));

		for (const auto& function : object.at("f"))
			structure.functions.push_back(FunctionFromJson(function));

		return structure;
	}

	json EnumToJson(const Reflection::Enum& enumeration)
	{
		json members = json::array();

		for (const auto& [name, value] : enumeration.members)
			members.push_back({ { "f", name }, { "s", value } });

		return {
			{ "ma", enumeration.memoryAddress },
			{ "f", enumeration.fullName },
			{ "c", enumeration.cppName },
			{ "t", enumeration.type },
			{ "sz", enumeration.size },
			{ "m", std::move(members) },
		};
	}

	Reflection::Enum EnumFromJson(const json& object)
	{
		Reflection::Enum enumeration;
		enumeration.memoryAddress = object.at("ma").get<uint64_t>();
		enumeration.fullName = object.at("f").get<std::string>();
		enumeration.cppName = object.at("c").get<std::string>();
		enumeration.type = object.at("t").get<std::string>();
		enumeration.size = object.at("sz").get<int>();

		for (const auto& member : object.at("m"))
			enumeration.members.emplace_back(member.at("f").get<std::string>(), member.at("s").get<int64_t>());

		return enumeration;
	}

	json PackageToJson(const Reflection::Package& package)
	{
		json structs = json::array();

		for (const auto& structure : package.structs)
			structs.push_back(StructToJson(structure));

		json classes = json::array();

		for (const auto& structure : package.classes)
			classes.push_back(StructToJson(structure));

		json enums = json::array();

		for (const auto& enumeration : package.enums)
			enums.push_back(EnumToJson(enumeration));

		return {
			{ "p", package.packageName },
			{ "i", package.index },
			{ "s", std::move(structs) },
			{ "c", std::move(classes) },
			{ "e", std::move(enums) },
		};
	}

	Reflection::Package PackageFromJson(const json& object)
	{
		Reflection::Package package;
		package.packageName = object.at("p").get<std::string>();
		package.index = object.at("i").get<int>();

		for (const auto& structure : object.at("s"))
			package.structs.push_back(StructFromJson(structure));

		for (const auto& structure : object.at("c"))
			package.classes.push_back(StructFromJson(structure));

		for (const auto& enumeration : object.at("e"))
			package.enums.push_back(EnumFromJson(enumeration));

		return package;
	}

	std::unexpected<std::string> Failure(std::string message)
	{
		Logger::Log(LogLevel::Error, "ENGINECORE", "%s", message.c_str());

		return std::unexpected(std::move(message));
	}

	std::expected<ProjectFile::LoadedProject, std::string> ReadProject(const json& project, Reflection::Database& database)
	{
		auto config = EngineConfig::FromToml(project.at("EngineConfig").get<std::string>());
		if (!config)
			return Failure("Project engine config is invalid: " + config.error());

		const auto& unorderedMaps = project.at("unordered_maps");

		if (!unorderedMaps.contains("FNameCache") || !unorderedMaps.contains("OverridingStructs"))
			return Failure("Project corrupted! (-4)");

		ProjectFile::LoadedProject loaded{ std::move(*config), {} };

		for (const auto& [key, value] : unorderedMaps.at("FNameCache").items())
		{
			uint32_t index = 0;
			const auto [end, error] = std::from_chars(key.data(), key.data() + key.size(), index);

			if (error != std::errc() || end != key.data() + key.size())
				return Failure("Project corrupted! Invalid FName index \"" + key + "\"");

			loaded.names.emplace(index, value.get<std::string>());
		}

		for (const auto& [key, value] : unorderedMaps.at("OverridingStructs").items())
			database.OverridingStructs().emplace(key, StructFromJson(value));

		const auto& vectors = project.at("vectors");

		if (!vectors.contains("Packages") || !vectors.contains("CustomStructs"))
			return Failure("Project corrupted! (-5)");

		for (const auto& package : vectors.at("Packages"))
			database.Packages().push_back(PackageFromJson(package));

		database.Finish();

		if (const auto unknownTypes = vectors.find("UnknownProperties"); unknownTypes != vectors.end() && unknownTypes->is_array())
			database.SetUnknownTypes(unknownTypes->get<std::vector<std::string>>());

		for (const auto& structure : vectors.at("CustomStructs"))
			database.CustomStructs().push_back(StructFromJson(structure));

		return loaded;
	}
}

namespace ProjectFile
{
	bool Save(const std::filesystem::path& path, const EngineConfig& config, const Reflection::Database& database, const std::unordered_map<uint32_t, std::string>& names, DumpProgress& progress)
	{
		Logger::Log(LogLevel::Info, "ENGINECORE", "Saving to disk...");

		progress.Begin(saveProgressTotal);

		const auto reportStage = [&progress](const int64_t stageBegin, const int64_t stageEnd, const size_t completed, const size_t count)
		{ progress.done = stageBegin + (stageEnd - stageBegin) * static_cast<int64_t>(completed) / static_cast<int64_t>(std::max<size_t>(count, 1)); };

		json nameCache = json::object();
		size_t namesWritten = 0;

		for (const auto& [index, name] : names)
		{
			nameCache[std::to_string(index)] = name;
			reportStage(0, namesProgressEnd, ++namesWritten, names.size());
		}

		json overridingStructs = json::object();

		for (const auto& [fullName, structure] : database.OverridingStructs())
			overridingStructs[fullName] = StructToJson(structure);

		json packages = json::array();
		const auto& databasePackages = database.Packages();

		for (const auto& package : databasePackages)
		{
			packages.push_back(PackageToJson(package));
			reportStage(namesProgressEnd, packagesProgressEnd, packages.size(), databasePackages.size());
		}

		json customStructs = json::array();

		for (const auto& structure : database.CustomStructs())
			customStructs.push_back(StructToJson(structure));

		const json project{
			{ "EngineConfig", config.ToToml() },
			{ "unordered_maps", { { "FNameCache", std::move(nameCache) }, { "OverridingStructs", std::move(overridingStructs) } } },
			{ "vectors", { { "Packages", std::move(packages) }, { "UnknownProperties", database.UnknownTypes() }, { "CustomStructs", std::move(customStructs) } } },
		};

		const auto text = project.dump(-1, ' ', false, json::error_handler_t::replace);
		progress.done = serializeProgressEnd;

		const size_t paddingBytes = blockSize - text.length() % blockSize;
		std::vector<unsigned char> plainBytes(text.length() + paddingBytes, 0);
		std::memcpy(plainBytes.data(), text.data(), text.length());

		std::ofstream file(path, std::ios::binary);
		if (!file)
		{
			Logger::Log(LogLevel::Error, "ENGINECORE", "Couldn't open %s for writing", path.string().c_str());
			return false;
		}

		for (size_t offset = 0; offset < plainBytes.size(); offset += encryptionSliceSize)
		{
			const auto sliceSize = std::min(encryptionSliceSize, plainBytes.size() - offset);
			const auto encrypted = Transform(plainBytes.data() + offset, sliceSize, true);

			file.write(reinterpret_cast<const char*>(encrypted.get()), static_cast<std::streamsize>(sliceSize));

			if (!file)
			{
				Logger::Log(LogLevel::Error, "ENGINECORE", "Couldn't write %s", path.string().c_str());
				return false;
			}

			reportStage(serializeProgressEnd, saveProgressTotal, offset + sliceSize, plainBytes.size());
		}

		progress.Finish();

		Logger::Log(LogLevel::Info, "ENGINECORE", "Saved!");

		return true;
	}

	std::expected<LoadedProject, std::string> Load(const std::filesystem::path& path, Reflection::Database& database)
	{
		std::ifstream file(path, std::ios::binary | std::ios::ate);
		if (!file)
			return Failure("Error opening file!");

		const auto fileSize = static_cast<size_t>(file.tellg());
		file.seekg(0, std::ios::beg);

		if (fileSize < minimumFileSize || fileSize % blockSize != 0)
			return Failure("File invalid!");

		std::vector<unsigned char> encrypted(fileSize);

		if (!file.read(reinterpret_cast<char*>(encrypted.data()), static_cast<std::streamsize>(fileSize)))
			return Failure("Failed to read file!");

		const auto decrypted = Transform(encrypted.data(), encrypted.size(), false);
		const auto* text = reinterpret_cast<const char*>(decrypted.get());

		if (std::memcmp(text, projectPrefix.data(), projectPrefix.size()) != 0)
			return Failure("Wrong decryption key!");

		const auto project = json::parse(std::string_view(text, strnlen(text, fileSize)), nullptr, false);

		if (project.is_discarded() || !project.is_object())
			return Failure("Project corrupted! (-3)");

		database.Clear();

		try
		{
			auto loaded = ReadProject(project, database);

			if (!loaded)
				database.Clear();

			return loaded;
		}
		catch (const json::exception& exception)
		{
			database.Clear();

			return Failure(std::string("Project corrupted! ") + exception.what());
		}
	}
}
