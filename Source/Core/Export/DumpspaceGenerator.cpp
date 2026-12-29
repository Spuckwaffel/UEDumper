#include "Core/Export/DumpspaceGenerator.hpp"

#include "Core/Base/Logger.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace DumpspaceGenerator
{
	namespace
	{
		constexpr uint64_t OutParmFlag = 0x0000000000000100;
		constexpr uint64_t ConstParmFlag = 0x0000000000000002;
		constexpr uint64_t ReferenceParmFlag = 0x0000000008000000;
		constexpr int DumpspaceVersion = 10202;

		struct Collected
		{
			std::vector<std::pair<std::string, uint64_t>> offsets;
			nlohmann::json classes = nlohmann::json::array();
			nlohmann::json functions = nlohmann::json::array();
			nlohmann::json structs = nlohmann::json::array();
			nlohmann::json enums = nlohmann::json::array();
		};

		nlohmann::json TypeToJson(const Reflection::FieldType& type)
		{
			nlohmann::json subTypes = nlohmann::json::array();

			if (!type.IsDelegate())
			{
				for (const auto& subType : type.subTypes)
					subTypes.push_back(TypeToJson(subType));
			}

			nlohmann::json typeArray = nlohmann::json::array();
			typeArray.push_back(type.name);
			typeArray.push_back(std::string(1, type.TypeShort()));
			typeArray.push_back(type.IsPointer() ? "*" : "");
			typeArray.push_back(std::move(subTypes));

			return typeArray;
		}

		std::string ParameterKind(const uint64_t propertyFlags)
		{
			const bool isReference = (propertyFlags & ReferenceParmFlag) != 0;

			if (isReference && (propertyFlags & ConstParmFlag))
				return "const &";

			if (isReference || (propertyFlags & OutParmFlag))
				return "&";

			return {};
		}

		std::string OffsetName(const std::string& configName)
		{
			std::string offsetName = "OFFSET_";

			for (const char character : configName)
				offsetName += static_cast<char>(std::toupper(static_cast<unsigned char>(character)));

			return offsetName;
		}

		void CollectStructs(const std::vector<Reflection::Struct>& structures, Collected& collected)
		{
			for (const auto& structure : structures)
			{
				nlohmann::json membersArray = nlohmann::json::array();

				nlohmann::json inheritInfo = nlohmann::json::array();
				if (structure.inherited)
				{
					for (const auto* super : structure.supers)
						inheritInfo.push_back(super->cppName);
				}

				nlohmann::json inheritInfoDescription;
				inheritInfoDescription["__InheritInfo"] = std::move(inheritInfo);
				membersArray.push_back(std::move(inheritInfoDescription));

				nlohmann::json classSize;
				classSize["__MDKClassSize"] = structure.size;
				membersArray.push_back(std::move(classSize));

				for (const auto& member : structure.definedMembers)
				{
					if (member.missed)
						continue;

					const int arrayDim = std::max(member.arrayDim, 1);

					nlohmann::json memberJson;

					if (member.isBit)
						memberJson[member.name] = std::make_tuple(TypeToJson(member.type), member.offset, member.size, 1, member.bitOffset);
					else
						memberJson[member.name] = std::make_tuple(TypeToJson(member.type), member.offset, member.size / arrayDim, arrayDim);

					membersArray.push_back(std::move(memberJson));
				}

				nlohmann::json structJson;
				structJson[structure.cppName] = std::move(membersArray);

				if (structure.isClass)
					collected.classes.push_back(std::move(structJson));
				else
					collected.structs.push_back(std::move(structJson));

				if (structure.functions.empty())
					continue;

				nlohmann::json functionsArray = nlohmann::json::array();

				for (const auto& function : structure.functions)
				{
					nlohmann::json parameters = nlohmann::json::array();

					for (const auto& parameter : function.parameters)
					{
						const auto parameterKind = ParameterKind(parameter.propertyFlags);
						parameters.push_back(std::make_tuple(TypeToJson(parameter.type), parameterKind, parameter.name));
					}

					nlohmann::json functionJson;
					functionJson[function.cppName] = std::make_tuple(TypeToJson(function.returnType), std::move(parameters), function.CodeOffset(), function.functionFlags);
					functionsArray.push_back(std::move(functionJson));
				}

				nlohmann::json functionsJson;
				functionsJson[structure.cppName] = std::move(functionsArray);
				collected.functions.push_back(std::move(functionsJson));
			}
		}

		void CollectEnums(const std::vector<Reflection::Enum>& enums, Collected& collected)
		{
			for (const auto& enumeration : enums)
			{
				nlohmann::json members = nlohmann::json::array();

				for (const auto& [memberName, memberValue] : enumeration.members)
				{
					nlohmann::json memberJson;
					memberJson[memberName] = memberValue;
					members.push_back(std::move(memberJson));
				}

				nlohmann::json enumJson;
				enumJson[enumeration.cppName] = std::make_tuple(std::move(members), enumeration.type);
				collected.enums.push_back(std::move(enumJson));
			}
		}

		bool WriteFile(const std::filesystem::path& path, const std::string& timeStamp, nlohmann::json data, const bool withCredit)
		{
			nlohmann::json document;
			document["updated_at"] = timeStamp;
			document["version"] = DumpspaceVersion;
			document["data"] = std::move(data);

			if (withCredit)
			{
				nlohmann::json credit;
				credit["dumper_used"] = "UEDumper";
				credit["dumper_link"] = "https://github.com/Spuckwaffel/UEDumper";
				document["credit"] = std::move(credit);
			}

			std::ofstream file(path);
			if (!file)
			{
				Logger::Log(LogLevel::Error, "DUMPSPACE", "Failed to open %s", path.string().c_str());
				return false;
			}

			file << document.dump(-1, ' ', false, nlohmann::detail::error_handler_t::replace);
			return true;
		}

		bool WriteConfigFiles(const std::filesystem::path& directory, const EngineConfig& config, const std::filesystem::path& decryptionScriptPath)
		{
			const auto configPath = directory / "UEDumper.toml";

			std::ofstream configFile(configPath);
			if (!configFile)
			{
				Logger::Log(LogLevel::Error, "DUMPSPACE", "Failed to open %s", configPath.string().c_str());
				return false;
			}

			configFile << config.ToToml();

			const auto scriptPath = directory / "UEDumper.lua";

			std::error_code errorCode;

			if (decryptionScriptPath.empty())
			{
				std::filesystem::remove(scriptPath, errorCode);
				return true;
			}

			std::filesystem::copy_file(decryptionScriptPath, scriptPath, std::filesystem::copy_options::overwrite_existing, errorCode);
			if (errorCode)
			{
				Logger::Log(LogLevel::Error, "DUMPSPACE", "Couldn't copy the decryption script %s: %s", decryptionScriptPath.string().c_str(), errorCode.message().c_str());
				return false;
			}

			return true;
		}
	}

	bool Generate(const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& outputDirectory, const std::filesystem::path& decryptionScriptPath, DumpProgress& progress)
	{
		progress.Begin(static_cast<int64_t>(config.offsets.size() + database.Packages().size()));

		Collected collected;

		for (const auto& offset : config.offsets)
		{
			if (offset.rva == 0)
				Logger::Log(LogLevel::Warning, "DUMPSPACE", "Offset %s has no resolved RVA, skipping", offset.name.c_str());
			else
			{
				collected.offsets.emplace_back(OffsetName(offset.name), offset.rva);

				if (!offset.module.empty())
					Logger::Log(LogLevel::Warning, "DUMPSPACE", "Offset %s is relative to %s, not the main module; Dumpspace has no field for the module", offset.name.c_str(), offset.module.c_str());
			}

			progress.Advance();
		}

		if (config.processEventIndex >= 0)
			collected.offsets.emplace_back("INDEX_PROCESSEVENT", config.processEventIndex);

		if (config.drawTransitionIndex >= 0)
			collected.offsets.emplace_back("INDEX_DRAWTRANSITION", config.drawTransitionIndex);

		for (const auto& package : database.Packages())
		{
			if (progress.IsCancelled())
				return false;

			CollectStructs(package.structs, collected);
			CollectStructs(package.classes, collected);
			CollectEnums(package.enums, collected);

			progress.Advance();
		}

		const auto directory = outputDirectory / "Dumpspace";

		std::error_code errorCode;
		std::filesystem::create_directories(directory, errorCode);
		if (errorCode)
		{
			Logger::Log(LogLevel::Error, "DUMPSPACE", "Failed to create directory %s: %s", directory.string().c_str(), errorCode.message().c_str());
			return false;
		}

		const auto timeStamp = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());

		const bool written = WriteFile(directory / "OffsetsInfo.json", timeStamp, nlohmann::json(collected.offsets), true) && WriteFile(directory / "ClassesInfo.json", timeStamp, std::move(collected.classes), false) &&
							 WriteFile(directory / "FunctionsInfo.json", timeStamp, std::move(collected.functions), false) && WriteFile(directory / "StructsInfo.json", timeStamp, std::move(collected.structs), false) &&
							 WriteFile(directory / "EnumsInfo.json", timeStamp, std::move(collected.enums), false) && WriteConfigFiles(directory, config, decryptionScriptPath);

		if (written)
			progress.Finish();

		return written;
	}
}
