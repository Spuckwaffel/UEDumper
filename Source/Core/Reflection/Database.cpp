#include "Core/Reflection/Database.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Reflection/BasicTypes.hpp"

#include <algorithm>
#include <format>
#include <functional>

namespace Reflection
{
	namespace
	{
		constexpr std::string_view objectStructFullName = "/Script/CoreUObject.Object";

		std::string EnumTypeFromSize(const int size)
		{
			if (size > static_cast<int>(sizeof(int32_t)))
				return std::string(BasicTypes::UInt64);

			if (size > static_cast<int>(sizeof(int16_t)))
				return std::string(BasicTypes::UInt32);

			if (size > static_cast<int>(sizeof(int8_t)))
				return std::string(BasicTypes::UInt16);

			return std::string(BasicTypes::UInt8);
		}

		int MembersEnd(const Struct& structure)
		{
			int end = 0;

			for (const auto& member : structure.definedMembers)
				end = std::max(end, member.offset + (member.isBit ? 1 : member.size));

			return end;
		}

		Package* OwningPackage(const TypeInfo& info)
		{
			switch (info.kind)
			{
			case TypeKind::Enum: return info.enumeration->owningPackage;
			default: return info.structure->owningPackage;
			}
		}

		void AddDependency(Package& package, const TypeInfo& info)
		{
			Package* targetPackage = OwningPackage(info);

			if (targetPackage && targetPackage->index != package.index)
				package.dependencyPackages.insert(targetPackage);
		}
	}

	const TypeInfo* Database::FindType(const std::string& cppName) const
	{
		if (const auto found = typeInfos.find(cppName); found != typeInfos.end())
			return &found->second;

		const auto found = typeInfosByEngineName.find(cppName);

		return found != typeInfosByEngineName.end() ? &found->second : nullptr;
	}

	Struct* Database::FindStructByCppName(const std::string& cppName) const
	{
		const auto* info = FindType(cppName);

		return info ? info->structure : nullptr;
	}

	Enum* Database::FindEnumByCppName(const std::string& cppName) const
	{
		const auto* info = FindType(cppName);

		return info ? info->enumeration : nullptr;
	}

	std::unordered_map<uint64_t, int> Database::CustomExecCounts() const
	{
		std::unordered_map<uint64_t, int> counts;

		for (const auto& package : packages)
		{
			for (const auto* structures : { &package.classes, &package.structs })
			{
				for (const auto& structure : *structures)
				{
					for (const auto& function : structure.functions)
					{
						if (function.customExecOffset != 0)
							counts[function.customExecOffset]++;
					}
				}
			}
		}

		return counts;
	}

	int Database::ContainerSize() const
	{
		const auto* set = FindType("TSet");

		return set && set->structure ? set->structure->size : sparseContainerSize;
	}

	Struct* Database::FindStruct(const std::string& fullName)
	{
		for (auto& package : packages)
		{
			for (auto& structure : package.structs)
			{
				if (EngineName::Equals(structure.fullName, fullName))
					return &structure;
			}

			for (auto& structure : package.classes)
			{
				if (EngineName::Equals(structure.fullName, fullName))
					return &structure;
			}
		}

		return nullptr;
	}

	void Database::OverrideStruct(const Struct& structure)
	{
		overridingStructs.try_emplace(structure.fullName, structure);
	}

	void Database::CreateStruct(const Struct& structure)
	{
		if (std::ranges::find(customStructs, structure) != customStructs.end())
			return;

		customStructs.push_back(structure);
	}

	void Database::CreateEnum(const Enum& enumeration)
	{
		if (std::ranges::find(customEnums, enumeration) != customEnums.end())
			return;

		customEnums.push_back(enumeration);
	}

	void Database::OverrideStructMembers(const Struct& structure)
	{
		overridingStructMembers.try_emplace(structure.fullName, structure);
	}

	bool Database::AddMember(Struct& structure, const Member& member)
	{
		const int inheritedSize = structure.InheritedSize();

		if (member.offset < inheritedSize)
		{
			Logger::Log(LogLevel::Warning, "CORE", "Add member failed: offset 0x%X is below base class offset 0x%X!", member.offset, inheritedSize);
			return false;
		}

		if (member.offset > structure.size)
		{
			Logger::Log(LogLevel::Warning, "CORE", "Add member failed: offset 0x%X is greater than class size 0x%X!", member.offset, structure.size);
			return false;
		}

		if (member.offset + member.size > structure.size)
		{
			Logger::Log(LogLevel::Warning, "CORE", "Add member failed: offset 0x%X with size %d is greater than class size 0x%X!", member.offset, member.size, structure.size);
			return false;
		}

		if (member.size > structure.size - inheritedSize)
		{
			Logger::Log(LogLevel::Warning, "CORE", "Add member failed: member is too large for class (%d / %d)", member.size, structure.size - inheritedSize);
			return false;
		}

		auto& members = structure.definedMembers;

		if (members.empty())
		{
			members.push_back(member);
			return true;
		}

		for (size_t index = 0; index < members.size(); index++)
		{
			const auto& nextMember = members[index];

			if (member.offset < nextMember.offset)
			{
				if (member.offset + member.size > nextMember.offset)
				{
					Logger::Log(LogLevel::Warning, "CORE", "Add member failed: member is interferring other member (0x%X -> 0x%X -!- 0x%X)", member.offset, member.offset + member.size, nextMember.offset);
					return false;
				}

				members.insert(members.begin() + static_cast<std::ptrdiff_t>(index), member);
				return true;
			}

			if (member.offset == nextMember.offset)
			{
				if (!member.isBit || !nextMember.isBit)
				{
					Logger::Log(LogLevel::Warning, "CORE", "Add member failed: attempted to override a existing member (one of them is not a bit) (isBit: %d isBit %d)", member.isBit, nextMember.isBit);
					return false;
				}

				if (member.bitOffset == nextMember.bitOffset)
				{
					Logger::Log(LogLevel::Warning, "CORE", "Add member failed: attempted to override a existing member (both have the same botOffset) (%d, %d)", member.bitOffset, nextMember.bitOffset);
					return false;
				}

				if (member.bitOffset < nextMember.bitOffset)
				{
					members.insert(members.begin() + static_cast<std::ptrdiff_t>(index), member);
					return true;
				}
			}

			if (index == members.size() - 1)
			{
				members.push_back(member);
				return true;
			}
		}

		return false;
	}

	void Database::AddMembersAndCook(Struct& structure, const std::vector<Member>& members)
	{
		for (const auto& member : members)
			AddMember(structure, member);

		Cook(structure);
	}

	void Database::Cook(Struct& structure)
	{
		structure.cookedMembers.clear();
		structure.undefinedMembers.clear();

		const auto applyRealMemberSize = [this](Member& member)
		{
			if (member.type.IsPointer())
				return;

			const auto* info = FindType(member.type.name);
			if (!info || (info->kind != TypeKind::Struct && info->kind != TypeKind::Class))
				return;

			if (!info->structure->noFixedSize && info->structure->maxSize > 0)
				member.size = info->structure->maxSize * (member.arrayDim <= 0 ? 1 : member.arrayDim);
		};

		const auto addUnknownMember = [&structure](const int from, const int to, const int special)
		{
			Member unknown;
			unknown.missed = true;
			unknown.size = to - from;
			unknown.name = std::format("UnknownData{:02}_{}[0x{:X}]", structure.unknownCount++, special, unknown.size);
			unknown.type = FieldType(false, PropertyKind::BoolProperty, std::string(BasicTypes::UnsignedChar));
			unknown.offset = from;

			structure.undefinedMembers.push_back(std::move(unknown));
			structure.cookedMembers.emplace_back(false, static_cast<int>(structure.undefinedMembers.size()) - 1);
		};

		const auto addUnknownBits = [&structure, &addUnknownMember](int startOffset, const int endOffset, int startBit, const int endBit)
		{
			if (endOffset < startOffset)
				return;

			if (endOffset == startOffset && startBit >= endBit)
				return;

			if (endOffset - startOffset > 1)
			{
				addUnknownMember(startBit == 0 ? startOffset : startOffset + 1, endOffset, 3);

				if (endBit == 0)
					return;

				startOffset = endOffset;
				startBit = 0;
			}

			while (startOffset != endOffset || startBit != endBit)
			{
				Member unknown;
				unknown.missed = true;
				unknown.name = std::format("UnknownBit{:02}", structure.unknownCount++);
				unknown.offset = startOffset;
				unknown.size = 1;
				unknown.type = FieldType(false, PropertyKind::BoolProperty, std::string(BasicTypes::UnsignedChar));
				unknown.isBit = true;
				unknown.bitOffset = startBit++;

				if (startBit >= 8)
				{
					startBit %= 8;
					startOffset++;
				}

				structure.undefinedMembers.push_back(std::move(unknown));
				structure.cookedMembers.emplace_back(false, static_cast<int>(structure.undefinedMembers.size()) - 1);
			}
		};

		if (structure.size - structure.InheritedSize() == 0)
			return;

		auto& members = structure.definedMembers;

		size_t firstOwned = 0;

		if (structure.inherited && !structure.supers.empty())
		{
			const int superSize = structure.supers.front()->maxSize;

			while (firstOwned < members.size() && members[firstOwned].offset < superSize)
				firstOwned++;

			if (firstOwned > 0)
			{
				Logger::Log(LogLevel::Warning, "CORE", "%s: %zu members overlap the members of %s and are left out of the layout", structure.cppName.c_str(), firstOwned, structure.supers.front()->cppName.c_str());
			}
		}

		if (members.size() == firstOwned)
		{
			if (structure.inherited && !structure.supers.empty())
			{
				const auto* superStruct = structure.supers.front();

				if (structure.maxSize - superStruct->maxSize > 0)
					addUnknownMember(superStruct->maxSize, structure.maxSize, 1);
			}
			else if (structure.maxSize > 0)
			{
				addUnknownMember(0, structure.maxSize, 2);
			}

			return;
		}

		if (structure.inherited && !structure.supers.empty())
		{
			const auto* superStruct = structure.supers.front();

			if (superStruct->maxSize < members[firstOwned].offset)
			{
				if (superStruct->maxSize == 0 && EngineName::Equals(superStruct->fullName, objectStructFullName))
					Logger::Log(LogLevel::Error, "ENGINECORE", "%s maxSize is zero! SDK for %s may not work correctly!", superStruct->fullName.c_str(), structure.fullName.c_str());

				addUnknownMember(superStruct->maxSize, members[firstOwned].offset, 8);
			}
		}
		else if (members.front().offset != 0)
		{
			addUnknownMember(0, members.front().offset, 7);
		}

		const auto& firstMember = members[firstOwned];

		if (firstMember.isBit)
			addUnknownBits(firstMember.offset, firstMember.offset, 0, firstMember.bitOffset);

		for (size_t index = firstOwned; index + 1 < members.size(); index++)
		{
			auto& currentMember = members[index];
			const auto& nextMember = members[index + 1];

			structure.cookedMembers.emplace_back(true, static_cast<int>(index));

			if (currentMember.isBit)
			{
				if (nextMember.isBit)
				{
					if (currentMember.offset == nextMember.offset && nextMember.bitOffset - currentMember.bitOffset > 1)
					{
						addUnknownBits(currentMember.offset, nextMember.offset, currentMember.bitOffset + 1, nextMember.bitOffset);
						continue;
					}

					if (nextMember.offset > currentMember.offset)
					{
						int startBitOffset = currentMember.bitOffset + 1;
						int startOffset = currentMember.offset;

						if (currentMember.bitOffset == 7)
						{
							startBitOffset = 0;
							startOffset++;
						}

						addUnknownBits(startOffset, nextMember.offset, startBitOffset, nextMember.bitOffset);
						continue;
					}
				}

				if (nextMember.offset - currentMember.offset > 1)
					addUnknownMember(currentMember.offset + 1, nextMember.offset, 5);

				continue;
			}

			applyRealMemberSize(currentMember);

			if (nextMember.offset - (currentMember.offset + currentMember.size) > 0)
				addUnknownMember(currentMember.offset + currentMember.size, nextMember.offset, 6);

			if (nextMember.isBit && nextMember.bitOffset > 0)
				addUnknownBits(nextMember.offset, nextMember.offset, 0, nextMember.bitOffset);
		}

		structure.cookedMembers.emplace_back(true, static_cast<int>(members.size()) - 1);

		auto& lastMember = members.back();
		applyRealMemberSize(lastMember);

		if (lastMember.offset + lastMember.size < structure.maxSize)
			addUnknownMember(lastMember.offset + lastMember.size, structure.maxSize, 7);
	}

	void Database::Finish()
	{
		typeInfos.clear();
		typeInfosByEngineName.clear();

		for (auto& package : packages)
		{
			for (auto& structure : package.structs)
				structure.maxSize = structure.size;

			for (auto& structure : package.classes)
				structure.maxSize = structure.size;
		}

		std::unordered_map<std::string, Enum*> enumLookup;
		std::unordered_map<std::string, int> enumSizes;
		std::unordered_set<std::string> duplicatedClassNames;
		int duplicatedNameCount = 0;

		for (size_t packageIndex = 0; packageIndex < packages.size(); packageIndex++)
		{
			auto& package = packages[packageIndex];
			package.index = static_cast<int>(packageIndex);
			package.dependencyPackages.clear();
			package.combinedStructsAndClasses.clear();
			package.functions.clear();

			const auto registerStructs = [&](std::vector<Struct>& structures)
			{
				for (auto& structure : structures)
				{
					structure.owningPackage = &package;

					std::ranges::stable_sort(structure.definedMembers, [](const Member& left, const Member& right) { return left.offset != right.offset ? left.offset < right.offset : left.bitOffset < right.bitOffset; });

					structure.supers.clear();
					structure.superOfOthers.clear();

					if (typeInfos.contains(structure.cppName))
					{
						Logger::Log(LogLevel::Warning, "ENGINECORE", "Duplicate name found: %s", structure.cppName.c_str());

						duplicatedClassNames.insert(structure.cppName);
						structure.cppName += "dup_" + std::to_string(duplicatedNameCount++);
					}

					TypeInfo info;
					info.kind = structure.isClass ? TypeKind::Class : TypeKind::Struct;
					info.structure = &structure;
					typeInfos.try_emplace(structure.cppName, info);
					typeInfosByEngineName.try_emplace(structure.cppName, info);

					package.combinedStructsAndClasses.push_back(&structure);

					for (auto& function : structure.functions)
					{
						function.owningStruct = &structure;
						package.functions.push_back(&function);
					}

					if (!structure.isClass && structure.maxSize == 0)
					{
						structure.size = 1;
						structure.maxSize = 1;
					}
				}
			};

			registerStructs(package.classes);
			registerStructs(package.structs);

			for (auto& enumeration : package.enums)
			{
				enumeration.owningPackage = &package;

				TypeInfo info;
				info.kind = TypeKind::Enum;
				info.enumeration = &enumeration;
				typeInfos.try_emplace(enumeration.cppName, info);
				typeInfosByEngineName.try_emplace(enumeration.cppName, info);
			}
		}

		for (auto& package : packages)
		{
			const std::function<void(FieldType&, bool, bool)> resolveType = [this, &package, &resolveType](FieldType& type, const bool isSubType, const bool insideSignature)
			{
				const auto* info = type.clickable ? FindType(type.name) : nullptr;

				if (info)
				{
					type.info = info;

					const bool isPointer = type.kind == PropertyKind::ObjectProperty || type.kind == PropertyKind::ClassProperty;

					const bool needsDefinition = insideSignature ? info->kind == TypeKind::Enum : !isSubType || !isPointer;

					if (needsDefinition)
						AddDependency(package, *info);
				}

				for (auto& subType : type.subTypes)
					resolveType(subType, true, insideSignature || type.IsDelegate());
			};

			for (auto* structure : package.combinedStructsAndClasses)
			{
				for (const auto& member : structure->definedMembers)
				{
					if (member.type.kind == PropertyKind::EnumProperty && !enumSizes.contains(member.type.name))
						enumSizes.emplace(member.type.name, member.arrayDim > 0 ? member.size / member.arrayDim : member.size);
				}

				for (const auto& function : structure->functions)
				{
					for (const auto& parameter : function.parameters)
					{
						if (parameter.type.kind == PropertyKind::EnumProperty && parameter.size > 0 && !enumSizes.contains(parameter.type.name))
							enumSizes.emplace(parameter.type.name, parameter.size / std::max(parameter.arrayDim, 1));
					}

					if (function.returnType.kind == PropertyKind::EnumProperty && function.returnSize > 0 && !enumSizes.contains(function.returnType.name))
						enumSizes.emplace(function.returnType.name, function.returnSize);
				}

				for (const auto& superName : structure->superNames)
				{
					const auto* info = FindType(superName);
					if (!info || (info->kind != TypeKind::Class && info->kind != TypeKind::Struct) || info->structure == structure)
						continue;

					auto* superStruct = info->structure;

					structure->supers.push_back(superStruct);

					if (superStruct->owningPackage->index != package.index)
						package.dependencyPackages.insert(superStruct->owningPackage);

					superStruct->superOfOthers.push_back(structure);

					if (!structure->definedMembers.empty())
					{
						const int firstOffset = structure->definedMembers.front().offset;

						if (firstOffset < superStruct->maxSize && firstOffset >= MembersEnd(*superStruct))
							superStruct->maxSize = firstOffset;
					}
				}

				if (!structure->supers.empty())
				{
					const auto* superStruct = structure->supers.front();

					if (superStruct->maxSize > structure->maxSize)
					{
						structure->maxSize = superStruct->maxSize;
						structure->size = superStruct->maxSize;
					}
				}

				for (auto& member : structure->definedMembers)
				{
					if (!member.type.clickable)
						continue;

					const auto* info = FindType(member.type.name);
					if (!info)
						continue;

					if (duplicatedClassNames.contains(member.type.name))
					{
						member.type.clickable = false;
						member.type.kind = PropertyKind::Int8Property;
						member.arrayDim = member.size;
						member.name += "_unkBecDupClass_" + member.type.name;
						member.type.name = BasicTypes::UnsignedChar;
					}

					member.type.info = info;

					for (auto& subType : member.type.subTypes)
						resolveType(subType, true, member.type.IsDelegate());

					AddDependency(package, *info);
				}
			}

			for (auto* function : package.functions)
			{
				resolveType(function->returnType, false, false);

				for (auto& parameter : function->parameters)
					resolveType(parameter.type, false, false);
			}

			for (auto& enumeration : package.enums)
				enumLookup.try_emplace(MakeValidIdentifier(enumeration.cppName), &enumeration);
		}

		for (const auto& [enumName, enumSize] : enumSizes)
		{
			const auto found = enumLookup.find(MakeValidIdentifier(enumName));
			if (found == enumLookup.end())
				continue;

			found->second->type = EnumTypeFromSize(enumSize);
			found->second->size = enumSize;
		}

		for (auto& package : packages)
		{
			for (auto& structure : package.structs)
				Cook(structure);

			for (auto& structure : package.classes)
				Cook(structure);
		}

		unknownTypes.clear();

		for (const auto& package : packages)
		{
			for (const auto* structure : package.combinedStructsAndClasses)
			{
				for (const auto& member : structure->definedMembers)
				{
					if (!member.type.clickable || FindType(member.type.name) || std::ranges::find(unknownTypes, member.type.name) != unknownTypes.end())
						continue;

					unknownTypes.push_back(member.type.name);
				}
			}
		}
	}

	void Database::Clear()
	{
		packages.clear();
		typeInfos.clear();
		typeInfosByEngineName.clear();
		unknownTypes.clear();
		overridingStructs.clear();
		customStructs.clear();
		customEnums.clear();
		overridingStructMembers.clear();
	}
}
