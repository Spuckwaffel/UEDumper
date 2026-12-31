#include "Core/Export/MdkGenerator.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Engine/Decryption.hpp"
#include "Core/Export/BasicType.hpp"
#include "Core/Export/DecryptionWriter.hpp"
#include "Core/Export/ExportHelpers.hpp"
#include "Core/Export/Identifier.hpp"
#include "Core/Export/MdkTemplate.hpp"
#include "Core/Export/PackageSorter.hpp"
#include "Core/Layout/MemberOffsets.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <ranges>
#include <set>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace MdkGenerator
{
	namespace
	{
		constexpr uint64_t OutParmFlag = 0x0000000000000100;

		constexpr const char* MasterHeaderPreamble = R"(
/********************************************************
*                                                       *
*     MDK generated using UEDumper by Spuckwaffel.		*
*                                                       *
********************************************************/

/// Include this file into your project and link the mdk library from Library/.
/// Structs that couldn't be defined automatically are in Packages/BasicType.h.

#pragma once

#include "MDK/MDK.hpp"
#include "MDK/Containers.hpp"

)";

		constexpr std::string_view LibraryTypes[] = { "TArray", "FString", "TPair", "TSet", "TSetElement", "TMap" };

		struct MemberDecryption
		{
			std::set<std::string> hookedMembers;
			bool hasNameHooks = false;
		};

		MemberDecryption CollectMemberDecryption(const DecryptionWriter::DecryptionCode& decryption)
		{
			MemberDecryption memberDecryption;

			for (const auto& hook : decryption.hooks)
			{
				if (hook.starts_with("FName."))
				{
					memberDecryption.hasNameHooks = memberDecryption.hasNameHooks || hook != "FName.Header" && hook != "FName.Character" && hook != "FName.Entry";
					continue;
				}

				if (!std::ranges::contains(Decryption::pointNames, hook))
					memberDecryption.hookedMembers.insert(hook);
			}

			return memberDecryption;
		}

		std::string MemberDecryptFunction(const MemberDecryption& memberDecryption, const std::string& structName, const Reflection::Member& member)
		{
			constexpr int floatVectorSize = 3 * sizeof(float);
			constexpr int floatTransformSize = 12 * sizeof(float);

			const auto path = structName + "." + member.name;

			if (member.type.kind == PropertyKind::ArrayProperty && member.arrayDim <= 1)
			{
				const auto hookFunction = [&memberDecryption](const std::string& hookName) { return memberDecryption.hookedMembers.contains(hookName) ? "&MDKDecryption::" + DecryptionWriter::ApiName(hookName) : std::string("nullptr"); };

				const auto decryptData = hookFunction(path);
				const auto decryptCount = hookFunction(path + "_Num");
				const auto decryptCapacity = hookFunction(path + "_Max");

				if (decryptData == "nullptr" && decryptCount == "nullptr" && decryptCapacity == "nullptr")
					return {};

				return std::format("{}, 0, true, {}, {}", decryptData, decryptCount, decryptCapacity);
			}

			if (memberDecryption.hookedMembers.contains(path))
			{
				const auto decryptFunction = "&MDKDecryption::" + DecryptionWriter::ApiName(path);

				if (path != Decryption::relativeLocationPath && path != Decryption::componentToWorldPath)
					return decryptFunction;

				const bool holdsFloats = member.size == floatVectorSize || member.size == floatTransformSize;

				return std::format("{}, {}", decryptFunction, holdsFloats ? sizeof(float) : sizeof(double));
			}

			if (memberDecryption.hasNameHooks && member.type.name == "FName")
				return "&MDKDecryption::FNameRecord";

			return {};
		}

		bool IsStructType(const Reflection::FieldType& type)
		{
			return !type.name.empty() && type.name[0] == 'F';
		}

		void WriteMembers(std::ostream& stream, const Reflection::Struct& structure, const MemberDecryption& memberDecryption)
		{
			const std::string structName = Identifier::Sanitize(structure.cppName);

			std::unordered_map<std::string, int> definedMembers;

			for (const auto& member : structure.definedMembers)
			{
				if (member.missed)
					continue;

				std::string memberName = Identifier::Sanitize(member.name, true);
				if (member.name.empty())
					memberName = "noname";

				const std::string typeName = member.type.ToCpp();
				std::string macroType;

				if (IsStructType(member.type))
					macroType = "SMember(" + typeName + ")";
				else if (!member.type.clickable)
					macroType = "DMember(" + typeName + ")";
				else
					macroType = "CMember(" + typeName + ")";

				if (const auto it = definedMembers.find(memberName); it != definedMembers.end())
				{
					const int duplicateIndex = it->second++;
					memberName += std::to_string(duplicateIndex);
				}
				else
					definedMembers.emplace(memberName, 1);

				if (!memberName.empty() && std::isdigit(static_cast<unsigned char>(memberName[0])))
					memberName.insert(0, 1, '_');

				const std::string declaration = std::format("{:<50} {}", macroType, memberName);
				const int isBit = member.isBit ? 1 : 0;

				const auto decryptFunction = MemberDecryptFunction(memberDecryption, structName, member);
				const auto memberInfo = decryptFunction.empty() ? std::format("{{0x{:X}, {}, {}, {}}}", member.offset, member.size, isBit, member.bitOffset)
																: std::format("{{0x{:X}, {}, {}, {}, {}}}", member.offset, member.size, isBit, member.bitOffset, decryptFunction);

				if (IsStructType(member.type))
					stream << std::format("\t{:<110} OFFSET(GetStruct<T>, {})", declaration, memberInfo);
				else if (!member.type.clickable)
					stream << std::format("\t{:<110} OFFSET(Get<{}>, {})", declaration, typeName, memberInfo);
				else
					stream << std::format("\t{:<110} OFFSET(Get<T>, {})", declaration, memberInfo);

				stream << std::endl;
			}
		}

		bool IsLocated(const MemberDecryption& memberDecryption, const std::string_view structName, const std::string_view hookName)
		{
			return hookName.substr(0, hookName.find('.')) == structName && memberDecryption.hookedMembers.contains(std::string(hookName));
		}

		void WriteLocatedStruct(std::ostream& stream, const std::string_view functionName, const std::string_view typeName, const int componentCount, const std::string_view memberPath, const MemberDecryption& memberDecryption,
			const std::vector<std::string>& allNames)
		{
			if (!std::ranges::contains(allNames, typeName))
			{
				Logger::Log(LogLevel::Warning, "MDK GEN", "USceneComponent only gets %sAddress(): %s isn't in the dump", std::string(functionName).c_str(), std::string(typeName).c_str());
				return;
			}

			stream << std::format("\n\t[[nodiscard]] {0} {1}() const {{ return MDKHandler::Get<{0}>({1}Address())", typeName, functionName);

			if (memberDecryption.hookedMembers.contains(std::string(memberPath)))
				stream << std::format(".template GetStruct<{0}>({{0, MDKHandler::ClassSize<{0}>(), 0, 0, &MDKDecryption::{1}, MDKHandler::ClassSize<{0}>() / {2}}})", typeName, DecryptionWriter::ApiName(memberPath), componentCount);

			stream << "; }\n";
		}

		void WriteLocatedMembers(std::ostream& stream, const Reflection::Struct& structure, const std::string_view structName, const MemberDecryption& memberDecryption, const std::vector<std::string>& allNames)
		{
			constexpr int vectorComponents = 3;
			constexpr int transformComponents = 12;

			const auto writeAddress = [&stream](const std::string_view functionName, const std::string_view hookName)
			{
				stream << "\n\t/// Located by the decryption script\n";
				stream << std::format("\t[[nodiscard]] uint64_t {}Address() const {{ return IsValid() ? MDKDecryption::{}(MDKBase::Address(), 0) : 0; }}\n", functionName, DecryptionWriter::ApiName(hookName));
			};

			if (IsLocated(memberDecryption, structName, Decryption::boneTransformsAddressHook))
			{
				writeAddress("GetComponentSpaceTransforms", Decryption::boneTransformsAddressHook);
				stream << "\n\t[[nodiscard]] TArray<FTransform> GetComponentSpaceTransforms() const { return TArray<FTransform>(GetComponentSpaceTransformsAddress()); }\n";
			}

			if (IsLocated(memberDecryption, structName, Decryption::referenceSkeletonAddressHook))
				writeAddress("GetRefSkeleton", Decryption::referenceSkeletonAddressHook);

			if (IsLocated(memberDecryption, structName, Decryption::relativeLocationAddressHook))
			{
				writeAddress("GetRelativeLocation", Decryption::relativeLocationAddressHook);
				WriteLocatedStruct(stream, "GetRelativeLocation", "FVector", vectorComponents, Decryption::relativeLocationPath, memberDecryption, allNames);
			}

			if (IsLocated(memberDecryption, structName, Decryption::componentToWorldAddressHook))
			{
				writeAddress("GetComponentToWorld", Decryption::componentToWorldAddressHook);
				WriteLocatedStruct(stream, "GetComponentToWorld", "FTransform", transformComponents, Decryption::componentToWorldPath, memberDecryption, allNames);
			}

			if (IsLocated(memberDecryption, structName, Decryption::playerNameHook))
			{
				const auto nameMember =
					std::ranges::find_if(structure.definedMembers, [](const Reflection::Member& member) { return !member.missed && (EngineName::Equals(member.name, "PlayerNamePrivate") || EngineName::Equals(member.name, "PlayerName")); });

				if (nameMember != structure.definedMembers.end())
				{
					stream << "\n\t/// Decrypted by the decryption script\n";
					stream << std::format("\t[[nodiscard]] std::string GetPlayerName() const {{ return {}<FString>().ToString(&MDKDecryption::{}); }}\n", nameMember->name, DecryptionWriter::ApiName(Decryption::playerNameHook));
				}
			}
		}

		void WriteFunctions(std::ostream& stream, const Reflection::Struct& structure)
		{
			if (!structure.functions.empty())
				stream << "\n\n\t/// Functions" << std::endl;

			for (const auto& function : structure.functions)
			{
				stream << "\t// Function " << function.fullName << std::endl;

				std::string signature = function.returnType.ToCpp() + " " + function.cppName + "(";

				for (const auto& parameter : function.parameters)
				{
					signature += parameter.type.ToCpp();

					if (parameter.arrayDim > 1)
						signature += "*";
					else if (parameter.propertyFlags & OutParmFlag)
						signature += "&";

					signature += " " + parameter.name + ", ";
				}

				if (!function.parameters.empty())
					signature.erase(signature.size() - 2);

				signature += ");";

				stream << std::format("\t// {:<120} // {} {:<20} ", signature, function.OffsetText(), function.functionFlags) << std::endl;
			}
		}

		void WriteStructs(std::ostream& stream, const std::vector<Reflection::Struct*>& structures, std::vector<std::string>& allNames, const MemberDecryption& memberDecryption, const ExportOptions& options)
		{
			for (const auto* structure : structures)
			{
				const std::string structName = Identifier::Sanitize(structure->cppName);

				if (std::ranges::find(allNames, structName) != allNames.end())
					continue;
				allNames.push_back(structName);

				if (options.typeComments)
				{
					stream << (structure->isClass ? "/// Class " : "/// Struct ") << structure->fullName << std::endl;
					stream << "/// " << std::format("Size: 0x{:04X} (0x{:06X} - 0x{:06X})", structure->size - structure->InheritedSize(), structure->InheritedSize(), structure->size) << std::endl;
				}

				stream << "class " << structName;

				if (structure->inherited)
					stream << " : public " << Identifier::Sanitize(structure->supers[0]->cppName);
				else
					stream << " : public MDKBase";

				stream << "\n{ " << std::endl;

				stream << "\tfriend MDKHandler;\n";
				stream << "\tfriend MDKBase;\n";
				stream << "\tstatic inline constexpr uint64_t MDKClassSize = " << structure->size << ";\n\n";

				stream << "public:" << std::endl;

				WriteMembers(stream, *structure, memberDecryption);
				WriteLocatedMembers(stream, *structure, structName, memberDecryption, allNames);

				if (options.functionComments)
					WriteFunctions(stream, *structure);

				stream << "};\n\n";
			}
		}

		void WriteEnums(std::ostream& stream, const std::vector<Reflection::Enum>& enums, std::vector<std::string>& allNames, const ExportOptions& options)
		{
			for (const auto& enumeration : enums)
			{
				const auto enumName = Identifier::Sanitize(enumeration.cppName);

				if (std::ranges::find(allNames, enumName) != allNames.end())
					continue;

				allNames.push_back(enumName);

				if (options.typeComments)
				{
					stream << "/// Enum " << enumeration.fullName << std::endl;
					stream << "/// " << std::format("Size: 0x{:02}", enumeration.members.size()) << std::endl;
				}

				stream << "enum class " << enumName << " : " << enumeration.type << std::endl;
				stream << "{" << std::endl;

				size_t memberNumber = 0;
				std::vector<std::string> usedNames;

				for (const auto& [memberName, memberValue] : enumeration.members)
				{
					memberNumber++;

					std::string name = Identifier::Sanitize(memberName);

					if (name.empty())
						name = "noname";

					if (std::ranges::find(usedNames, name) != usedNames.end())
						name += std::to_string(memberNumber);

					usedNames.push_back(name);

					stream << std::format("\t{:<80} = {}{}", name, Identifier::EnumValue(enumeration.type, memberValue), memberNumber == enumeration.members.size() ? "" : ",") << std::endl;
				}

				stream << "};\n\n";
			}
		}

		void WritePackage(std::ostream& stream, const Reflection::Package& package, std::vector<std::string>& allNames, const MemberDecryption& memberDecryption, const ExportOptions& options)
		{
			for (const auto* dependency : package.dependencyPackages)
				stream << "/// dependency: " << dependency->packageName << std::endl;

			stream << "\n";

			WriteStructs(stream, package.combinedStructsAndClasses, allNames, memberDecryption, options);
			WriteEnums(stream, package.enums, allNames, options);
		}

		bool HasLevelCollection(const Reflection::Database& database)
		{
			for (const auto& package : database.Packages())
			{
				for (const auto* structure : package.combinedStructsAndClasses)
				{
					if (!EngineName::Equals(structure->fullName, "/Script/Engine.LevelCollection"))
						continue;

					return std::ranges::any_of(structure->definedMembers, [](const Reflection::Member& member) { return EngineName::Equals(member.name, "PersistentLevel") && !member.missed; });
				}
			}

			return false;
		}

		bool WriteGameInfo(const std::filesystem::path& path, const Reflection::Database& database, const EngineConfig& config, const TestTarget& testTarget)
		{
			std::ofstream stream(path);
			if (!stream)
			{
				Logger::Log(LogLevel::Error, "MDK GEN", "Failed to open %s", path.string().c_str());
				return false;
			}

			stream << "#pragma once\n\n";
			stream << "#include <cstdint>\n\n";
			stream << std::format("#define MDK_HAS_LEVEL_COLLECTION {}\n\n", HasLevelCollection(database) ? 1 : 0);
			stream << "namespace GameInfo\n{\n";
			stream << std::format("\tconstexpr const char* processName = \"{}\";\n", testTarget.processName);
			stream << std::format("\tconstexpr uint64_t gWorldRva = 0x{:X};\n", testTarget.gWorldRva);
			stream << std::format("\tconstexpr const char* gWorldModule = \"{}\";\n", testTarget.gWorldModule);
			stream << std::format("\tconstexpr const char* engineVersion = \"{}\";\n", config.VersionName());
			stream << "}\n";

			return true;
		}

		std::ofstream OpenFile(const std::filesystem::path& path)
		{
			std::error_code errorCode;
			std::filesystem::create_directories(path.parent_path(), errorCode);

			std::ofstream stream(path);
			if (!stream)
				Logger::Log(LogLevel::Error, "MDK GEN", "Failed to open %s", path.string().c_str());

			return stream;
		}

		bool WriteRuntimeLayout(const std::filesystem::path& path, const Reflection::Database& database, const EngineConfig& config, const MemberOffsets& offsets, const TestTarget& testTarget)
		{
			auto stream = OpenFile(path);
			if (!stream)
				return false;

			const auto& objectArray = config.objectArray;
			const auto& namePool = config.namePool;

			const auto namePoolKind = std::string(NamePoolKindName(namePool.kind));
			std::string namePoolKindName;

			for (const auto& part : std::views::split(namePoolKind, '-'))
			{
				std::string word(part.begin(), part.end());
				word[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(word[0])));
				namePoolKindName += word;
			}

			stream << "#pragma once\n\n";
			stream << "#include <cstdint>\n\n";
			stream << "namespace MDKLayout\n{\n";
			stream << "\tenum class NamePoolKind\n\t{\n\t\tPool,\n\t\tLegacyFlat,\n\t\tLegacyChunked,\n\t\tLegacyChunkTable,\n\t\tLegacyOffsets,\n\t};\n\n";

			stream << std::format("\tconstexpr uint64_t gObjectsRva = 0x{:X};\n", testTarget.gObjectsRva);
			stream << std::format("\tconstexpr uint64_t gNamesRva = 0x{:X};\n", testTarget.gNamesRva);
			stream << std::format("\tconstexpr uint64_t gWorldRva = 0x{:X};\n", testTarget.gWorldRva);
			stream << std::format("\tconstexpr uint64_t gEngineRva = 0x{:X};\n", testTarget.gEngineRva);
			stream << std::format("\tconstexpr uint64_t worldSignificanceManagersRva = 0x{:X};\n", testTarget.worldSignificanceManagersRva);
			stream << std::format("\tconstexpr const char* gObjectsModule = \"{}\";\n", testTarget.gObjectsModule);
			stream << std::format("\tconstexpr const char* gNamesModule = \"{}\";\n", testTarget.gNamesModule);
			stream << std::format("\tconstexpr const char* gWorldModule = \"{}\";\n", testTarget.gWorldModule);
			stream << std::format("\tconstexpr const char* gEngineModule = \"{}\";\n", testTarget.gEngineModule);
			stream << std::format("\tconstexpr const char* worldSignificanceManagersModule = \"{}\";\n\n", testTarget.worldSignificanceManagersModule);

			stream << std::format("\tconstexpr bool objectsChunked = {};\n", objectArray.chunked);
			stream << std::format("\tconstexpr bool objectsInlineChunks = {};\n", objectArray.inlineChunks);
			stream << std::format("\tconstexpr bool objectsPackedItems = {};\n", objectArray.packedItems);
			stream << std::format("\tconstexpr int objectsOffset = {};\n", ExportHelpers::SignedHex(objectArray.objectsOffset));
			stream << std::format("\tconstexpr int numElementsOffset = {};\n", ExportHelpers::SignedHex(objectArray.numElementsOffset));
			stream << std::format("\tconstexpr int elementsPerChunk = 0x{:X};\n", objectArray.elementsPerChunk);
			stream << std::format("\tconstexpr int itemStride = {};\n", objectArray.itemStride);
			stream << std::format("\tconstexpr int objectPointerOffset = {};\n", ExportHelpers::SignedHex(objectArray.objectPointerOffset));
			stream << std::format("\tconstexpr uint64_t chunkPadding = 0x{:X};\n", objectArray.chunkPadding);
			stream << std::format("\tconstexpr uint64_t pointerXorKey = 0x{:X};\n\n", objectArray.pointerXorKey);

			stream << std::format("\tconstexpr NamePoolKind namePoolKind = NamePoolKind::{};\n", namePoolKindName);
			stream << std::format("\tconstexpr int blocksOffset = {};\n", ExportHelpers::SignedHex(namePool.blocksOffset));
			stream << std::format("\tconstexpr int entryHeaderOffset = {};\n", ExportHelpers::SignedHex(namePool.entryHeaderOffset));
			stream << std::format("\tconstexpr int lengthShift = {};\n", namePool.lengthShift);
			stream << std::format("\tconstexpr int entryStride = {};\n", namePool.entryStride);
			stream << std::format("\tconstexpr int blockBits = {};\n", namePool.blockBits);
			stream << std::format("\tconstexpr int legacyChunksOffset = {};\n", ExportHelpers::SignedHex(namePool.legacyChunksOffset));
			stream << std::format("\tconstexpr int legacyNameOffset = {};\n", ExportHelpers::SignedHex(namePool.legacyNameOffset));
			stream << std::format("\tconstexpr int legacyHardcodedNames = {};\n", namePool.legacyHardcodedNames);
			stream << std::format("\tconstexpr bool casePreservingName = {};\n\n", config.features.casePreservingName);

			stream << std::format("\tconstexpr int nameSize = {};\n", offsets.name.record.size);
			stream << std::format("\tconstexpr int nameComparisonIndexOffset = {};\n", offsets.name.comparisonIndex);
			stream << std::format("\tconstexpr int nameNumberOffset = {};\n", offsets.name.DecodedNumberOffset());
			stream << std::format("\tconstexpr int nameDisplayIndexOffset = {};\n\n", offsets.name.displayIndex);

			stream << std::format("\tconstexpr int objectClassOffset = {};\n", ExportHelpers::SignedHex(offsets.object.classPrivate));
			stream << std::format("\tconstexpr int objectOuterOffset = {};\n", ExportHelpers::SignedHex(offsets.object.outerPrivate));
			stream << std::format("\tconstexpr int objectNameOffset = {};\n", ExportHelpers::SignedHex(offsets.object.namePrivate));
			stream << std::format("\tconstexpr int structSuperOffset = {};\n", ExportHelpers::SignedHex(offsets.structure.superStruct));
			stream << std::format("\tconstexpr int worldLevelCollectionsOffset = {};\n", WorldLevelCollectionsOffset(database));
			stream << "}\n";

			return true;
		}

		bool WriteContainerLayout(const std::filesystem::path& path, const Reflection::Database& database)
		{
			std::ofstream stream(path);
			if (!stream)
			{
				Logger::Log(LogLevel::Error, "MDK GEN", "Failed to open %s", path.string().c_str());
				return false;
			}

			stream << "#pragma once\n\n";
			stream << "namespace ContainerDetail\n{\n";
			stream << std::format("\tinline constexpr bool compactSets = {};\n", database.HasCompactContainers());
			stream << "}\n";

			return true;
		}

		bool WriteBasicType(const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& path)
		{
			std::ofstream stream(path);
			if (!stream)
			{
				Logger::Log(LogLevel::Error, "MDK GEN", "Failed to open %s", path.string().c_str());
				return false;
			}

			auto definitions = BasicType::Definitions(config, false, BasicType::TextSize(database), BasicType::LazyObjectPtrSize(database), BasicType::SoftObjectPtrSize(database), database.HasCompactContainers());
			std::erase_if(definitions, [](const BasicType::DefinedStruct& definition) { return std::ranges::contains(LibraryTypes, definition.name); });

			std::vector<std::string> missingDefinitions = database.UnknownTypes();
			std::erase_if(missingDefinitions, [](const std::string& name) { return std::ranges::contains(LibraryTypes, name); });

			for (const auto& definition : definitions)
			{
				if (const auto it = std::ranges::find(missingDefinitions, definition.name); it != missingDefinitions.end())
					missingDefinitions.erase(it);
			}

			ExportHelpers::WriteCredits(stream);
			stream << "#pragma once\n\n";
			stream << "/// This file contains all definitions of structs that werent defined automatically.\n\n";
			stream << "\n\n";

			for (const auto& missingDefinition : missingDefinitions)
			{
				Logger::Log(LogLevel::Info, "MDK GEN", "Info: Missing definition for struct %s", missingDefinition.c_str());
				stream << "//TODO: Define " << missingDefinition << "!\n\n\n";
			}

			for (const auto& definition : definitions)
			{
				stream << "/// Definition for " << definition.name << "\n";
				stream << definition.definition << "\n\n";
			}

			return true;
		}
	}

	void WarnUnusedFieldHooks(const Reflection::Database& database, const std::vector<std::string>& fieldHooks)
	{
		if (fieldHooks.empty())
			return;

		std::set<std::string> unusedHooks(fieldHooks.begin(), fieldHooks.end());

		for (const auto& package : database.Packages())
		{
			for (const auto* structure : package.combinedStructsAndClasses)
			{
				for (const auto& member : structure->definedMembers)
				{
					const auto path = structure->cppName + "." + member.name;

					unusedHooks.erase(path);

					if (member.type.kind != PropertyKind::ArrayProperty)
						continue;

					unusedHooks.erase(path + "_Num");
					unusedHooks.erase(path + "_Max");
				}
			}
		}

		for (const auto& hook : unusedHooks)
			Logger::Log(LogLevel::Warning, "MDK GEN", "The decryption script hooks %s, but there is no such field in the dump", hook.c_str());
	}

	int WorldLevelCollectionsOffset(const Reflection::Database& database)
	{
		for (const auto& package : database.Packages())
		{
			for (const auto* structure : package.combinedStructsAndClasses)
			{
				if (!EngineName::Equals(structure->fullName, "/Script/Engine.World"))
					continue;

				for (const auto& member : structure->definedMembers)
				{
					if (EngineName::Equals(member.name, "LevelCollections") && !member.missed)
						return member.offset;
				}
			}
		}

		return -1;
	}

	bool Generate(const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& outputDirectory, const TestTarget& testTarget, const ExportOptions& options, DumpProgress& progress)
	{
		Logger::Log(LogLevel::Info, "MDK GEN", "Baking MDK...");

		const auto mdkRoot = outputDirectory / "MDK";
		const auto packageDirectory = mdkRoot / "Packages";

		if (!ExportHelpers::PrepareDirectory(mdkRoot, "MDK GEN") || !ExportHelpers::PrepareDirectory(packageDirectory, "MDK GEN"))
			return false;

		if (!ExportHelpers::WriteTemplate(mdkRoot, MdkTemplate::Files(), "MDK GEN") || !WriteContainerLayout(mdkRoot / "Library" / "Include" / "MDK" / "ContainerLayout.hpp", database) ||
			!WriteGameInfo(mdkRoot / "Test" / "GameInfo.hpp", database, config, testTarget))
			return false;

		auto offsets = MemberOffsets::Compute(config);
		offsets.ApplyOverrides(config.memberOffsetOverrides);

		const DecryptionWriter::Target decryptionTarget{ "MDKDecryption", "#include \"MDK/Memory.hpp\"\n\n", "" };

		if (!DecryptionWriter::Write(mdkRoot / "Runtime" / "Decryption.hpp", decryptionTarget, offsets, testTarget.decryption) || !WriteRuntimeLayout(mdkRoot / "Runtime" / "Layout.hpp", database, config, offsets, testTarget))
			return false;

		const auto memberDecryption = CollectMemberDecryption(testTarget.decryption);

		WarnUnusedFieldHooks(database, testTarget.decryption.fieldHooks);

		std::ofstream masterHeader(mdkRoot / "MDKImports.h");
		if (!masterHeader)
		{
			Logger::Log(LogLevel::Error, "MDK GEN", "Failed to open %s", (mdkRoot / "MDKImports.h").string().c_str());
			return false;
		}

		masterHeader << MasterHeaderPreamble;
		masterHeader << "#include \"Runtime/Decryption.hpp\"\n\n";

		std::vector<PackageSorter::MergedPackage> mergedPackages;
		const auto sortedPackages = PackageSorter::Sort(database, mergedPackages, progress);

		if (progress.IsCancelled())
			return false;

		Logger::Log(LogLevel::Debug, "MDK GEN", "------sorted packages------");
		for (const auto* merged : sortedPackages)
			Logger::Log(LogLevel::Debug, "MDK GEN", "%s", merged->package.packageName.c_str());
		Logger::Log(LogLevel::Debug, "MDK GEN", "---------------------------");

		progress.Begin(static_cast<int64_t>(sortedPackages.size()));

		std::vector<std::string> allNames;

		for (const auto* merged : sortedPackages)
		{
			if (progress.IsCancelled())
				return false;

			const auto& packageName = merged->package.packageName;

			if (const auto comment = PackageSorter::MergedPackageComment(*merged); !comment.empty())
				masterHeader << comment << std::endl;

			Logger::Log(LogLevel::Info, "MDK GEN", "Baking package %s", packageName.c_str());

			masterHeader << "#include \"Packages/" + packageName + ".h\"" << std::endl;

			if (merged->package.packageName == "BasicType")
			{
				if (!WriteBasicType(database, config, packageDirectory / "BasicType.h"))
					return false;
			}
			else
			{
				std::ofstream packageStream(packageDirectory / (packageName + ".h"));
				ExportHelpers::WriteCredits(packageStream);
				packageStream << "#pragma once\n";
				WritePackage(packageStream, merged->package, allNames, memberDecryption, options);
			}

			progress.Advance();
		}

		masterHeader << "\n#include \"Runtime/Runtime.hpp\"\n";

		progress.Finish();
		return true;
	}
}
