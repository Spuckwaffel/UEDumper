#include "Core/Dump/StructDefinitionsDump.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Base/Logger.hpp"

#include <fstream>
#include <ranges>

namespace
{
	constexpr std::string_view spacing = "    ";
	constexpr int bitOffsetMarker = 99;

	const char* BoolText(const bool value)
	{
		return value ? "true" : "false";
	}

	void WriteFieldType(std::ofstream& file, const Reflection::FieldType& type)
	{
		file << "{" << BoolText(type.clickable) << ", PropertyKind::" << PropertyKindName(type.kind) << ", \"" << type.name << "\"";
	}

	void WriteStructs(std::ofstream& file, const EngineName::Map<Reflection::Struct>& structures)
	{
		for (const auto& structure : structures | std::views::values)
		{
			const std::string objectName = "s" + structure.cppName;

			file << spacing << "Reflection::Struct " << objectName << ";\n";
			file << spacing << objectName << ".fullName = \"" << structure.fullName << "\";\n";
			file << spacing << objectName << ".cppName = \"" << structure.cppName << "\";\n";
			file << spacing << objectName << ".size = " << structure.size << ";\n";
			file << spacing << objectName << ".inherited = " << BoolText(structure.inherited) << ";\n";
			file << spacing << objectName << ".isClass = " << BoolText(structure.isClass) << ";\n";
			file << spacing << objectName << ".definedMembers = std::vector<Reflection::Member> {\n";

			for (size_t index = 0; index < structure.cookedMembers.size(); index++)
			{
				const auto& member = structure.CookedMember(index);

				file << spacing << spacing << "{";
				WriteFieldType(file, member.type);

				if (!member.type.subTypes.empty())
				{
					file << ", std::vector<Reflection::FieldType>{";

					for (size_t subTypeIndex = 0; subTypeIndex < member.type.subTypes.size(); subTypeIndex++)
					{
						WriteFieldType(file, member.type.subTypes[subTypeIndex]);
						file << "}";

						if (subTypeIndex + 1 < member.type.subTypes.size())
							file << ",";
					}

					file << "}";
				}

				file << "}, \"" << member.name << "\", " << member.offset << ", " << member.size << ", " << member.arrayDim << ", " << BoolText(member.missed);

				if (member.isBit)
				{
					const int bitOffset = member.bitOffset >= bitOffsetMarker ? member.bitOffset - bitOffsetMarker : member.bitOffset;
					file << ", " << BoolText(member.isBit) << ", " << bitOffset << ", " << BoolText(member.userEdited);
				}

				file << "},\n";
			}

			file << spacing << "};\n";
			file << spacing << "database.OverrideStructMembers(" << objectName << ");\n\n\n";
		}
	}
}

namespace StructDefinitionsDump
{
	bool Generate(const Reflection::Database& database, const std::filesystem::path& directory)
	{
		const auto path = directory / "StructDefinitions.txt";

		std::ofstream file(path);
		if (!file)
		{
			Logger::Log(LogLevel::Error, "DUMP", "Couldn't open %s for writing", path.string().c_str());
			return false;
		}

		file << "/// All changes made to structs are dumped here.\n\n\n";

		file << "/// overrideStructs\n\n";
		WriteStructs(file, database.OverridingStructs());

		EngineName::Map<Reflection::Struct> customStructs;

		for (const auto& structure : database.CustomStructs())
			customStructs.try_emplace(structure.fullName, structure);

		file << "/// customStructs\n\n";
		WriteStructs(file, customStructs);

		file << "/// overridingStructMembers\n\n";
		WriteStructs(file, database.OverridingStructMembers());

		return static_cast<bool>(file);
	}
}
