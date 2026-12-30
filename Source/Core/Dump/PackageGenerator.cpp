#include "Core/Dump/PackageGenerator.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Detection/PointerValidation.hpp"
#include "Core/Dump/PredefinedStructs.hpp"
#include "Core/Dump/TypeResolver.hpp"
#include "Core/Objects/UClass.hpp"
#include "Core/Objects/UEnum.hpp"
#include "Core/Objects/UFunction.hpp"
#include "Core/Properties/BoolProperty.hpp"
#include "Core/Reflection/BasicTypes.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <cstring>
#include <format>
#include <limits>
#include <map>
#include <unordered_map>
#include <unordered_set>

using Reflection::FieldType;

namespace
{
	constexpr uint64_t parmFlag = 0x0000000000000080;
	constexpr uint64_t returnParmFlag = 0x0000000000000400;

	constexpr std::string_view corePackageName = "/Script/CoreUObject";
	constexpr std::string_view basicTypePackageName = "BasicType";
	constexpr std::string_view levelFullName = "/Script/Engine.Level";
	constexpr std::string_view actorFullName = "/Script/Engine.Actor";
	constexpr std::string_view urlFullName = "/Script/Engine.URL";
	constexpr std::string_view componentFullName = "/Script/Engine.ActorComponent";
	constexpr std::string_view textFullName = "/Custom/FText";
	constexpr std::string_view mapFullName = "/Custom/TMap";
	constexpr std::string_view setFullName = "/Custom/TSet";
	constexpr std::string_view coreUObjectPath = "/Script/CoreUObject.";

	constexpr int actorsArraySize = 0x10;
	constexpr int32_t maximumActorCount = 100000;
	constexpr int ownedComponentsArrayStride = 0x08;
	constexpr int ownedComponentsSetStride = 0x10;
	constexpr int ownedComponentsWindowTail = 0x60;
	constexpr int ownedComponentsDefaultStart = 0x100;
	constexpr int ownedComponentsDefaultEnd = 0x500;
	constexpr int32_t maximumComponentCount = 4096;
	constexpr int sampledComponentCount = 32;
	constexpr size_t sampledActorCount = 400;

	struct ArrayHeader
	{
		uint64_t data = 0;
		int32_t count = 0;
		int32_t capacity = 0;
	};

	std::string EnumTypeForValue(const uint64_t value)
	{
		using namespace Reflection::BasicTypes;

		if (value > std::numeric_limits<uint32_t>::max())
			return std::string(UInt64);

		if (value > std::numeric_limits<uint16_t>::max())
			return std::string(UInt32);

		if (value > std::numeric_limits<uint8_t>::max())
			return std::string(UInt16);

		return std::string(UInt8);
	}

	int EnumSizeForType(const std::string_view type)
	{
		using namespace Reflection::BasicTypes;

		if (type == UInt64 || type == UInt32 || type == UInt16 || type == UInt8)
			return Size(type);

		return 0;
	}

	bool CacheNames(Engine& engine, const std::vector<uint64_t>& objectAddresses, DumpProgress& progress)
	{
		Logger::Log(LogLevel::Debug, "ENGINECORE", "Caching FNames...");

		progress.BeginPhase(1, static_cast<int64_t>(objectAddresses.size()));

		std::string firstName;
		bool foundCorePackage = false;

		for (const auto objectAddress : objectAddresses)
		{
			if (progress.IsCancelled())
				return false;

			progress.Advance();

			if (!objectAddress)
				continue;

			const auto name = UObject(&engine, objectAddress).NameString();

			if (firstName.empty())
				firstName = name;

			foundCorePackage = foundCorePackage || EngineName::Equals(name, corePackageName);
		}

		if (!foundCorePackage)
		{
			Logger::Log(LogLevel::Error, "ENGINECORE", "ERROR: No object is named /Script/CoreUObject, the first one is \"%s\". This is most likely the result of an invalid FName offset or missing decryption!", firstName.c_str());
			return false;
		}

		Logger::Log(LogLevel::Debug, "ENGINECORE", "Cached all FNames!");

		return true;
	}

	GameStructSizes ReadGameStructSizes(Engine& engine, const std::vector<uint64_t>& objectAddresses, const std::string_view structClassName)
	{
		GameStructSizes sizes;

		const std::array<std::pair<std::string_view, int*>, 3> wantedClasses{ {
			{ "Object", &sizes.object },
			{ "Field", &sizes.field },
			{ structClassName, &sizes.structure },
		} };

		int foundCount = 0;

		for (const auto objectAddress : objectAddresses)
		{
			if (!objectAddress)
				continue;

			const UObject object(&engine, objectAddress);
			const auto name = object.NameString();

			const auto wanted = std::ranges::find_if(wantedClasses, [&name](const auto& wantedClass) { return EngineName::Equals(wantedClass.first, name); });
			if (wanted == wantedClasses.end() || *wanted->second > 0)
				continue;

			if (!EngineName::Equals(object.PathName(), std::string(coreUObjectPath) + name) || !object.IsA("Class"))
				continue;

			*wanted->second = object.As<UStruct>().PropertiesSize();

			if (++foundCount == static_cast<int>(wantedClasses.size()))
				break;
		}

		return sizes;
	}

	void ApplyTextSize(Reflection::Package& basicTypes, const int textSize)
	{
		const auto text = std::ranges::find(basicTypes.structs, std::string(textFullName), &Reflection::Struct::fullName);
		if (text == basicTypes.structs.end())
			return;

		text->size = textSize;
		text->maxSize = textSize;
	}

	void ApplyCompactContainers(Reflection::Package& basicTypes)
	{
		for (const auto containerFullName : { mapFullName, setFullName })
		{
			const auto container = std::ranges::find(basicTypes.structs, std::string(containerFullName), &Reflection::Struct::fullName);
			if (container == basicTypes.structs.end())
				continue;

			container->size = Reflection::compactContainerSize;
			container->maxSize = Reflection::compactContainerSize;

			std::erase_if(container->definedMembers, [](const Reflection::Member& member) { return member.offset >= Reflection::compactContainerSize; });
		}
	}

	void LogCustomExecs(const std::vector<Reflection::Package>& packages)
	{
		std::map<std::string, size_t> countsByClass;
		size_t total = 0;

		for (const auto& package : packages)
		{
			for (const auto* structures : { &package.classes, &package.structs })
			{
				for (const auto& structure : *structures)
				{
					for (const auto& function : structure.functions)
					{
						if (function.customExecOffset == 0)
							continue;

						countsByClass[function.customExecClass]++;
						total++;
					}
				}
			}
		}

		if (total == 0)
		{
			Logger::Log(LogLevel::Warning, "CORE", "The Exec hooks of the decryption script found no code for any function");
			return;
		}

		std::string classCounts;

		for (const auto& [className, count] : countsByClass)
			classCounts += std::format("{}{} {}", classCounts.empty() ? "" : ", ", className, count);

		Logger::Log(LogLevel::Info, "CORE", "The Exec hooks found code for %zu functions: %s", total, classCounts.c_str());
	}

	bool GenerateFunctions(Engine& engine, const UStruct& structure, std::vector<Reflection::Function>& functions, const DumpProgress& progress)
	{
		if (!structure.Children())
			return false;

		const uint64_t moduleBase = engine.GetProcess().MainModule().baseAddress;

		for (const auto& field : structure.ChildFields())
		{
			if (progress.IsCancelled())
				return false;

			if (!field.IsA("Function"))
				continue;

			const auto nativeFunction = field.As<UFunction>();

			Reflection::Function function;
			function.fullName = nativeFunction.PathName();
			function.cppName = nativeFunction.NameString();
			function.memoryAddress = nativeFunction.Address();
			function.flags = nativeFunction.FunctionFlags();
			function.functionFlags = TypeResolver::FunctionFlagsString(function.flags);
			function.parmsSize = nativeFunction.ParmsSize();
			const auto nativeCode = nativeFunction.NativeFunction();
			function.binaryOffset = engine.GetProcess().IsInsideMainModule(nativeCode) ? nativeCode - moduleBase : 0;

			if (const auto* decryption = engine.GetDecryption(); decryption && decryption->HasExecHooks())
			{
				const auto className = nativeFunction.Class().NameString();
				const auto customExec = nativeFunction.CustomExec(className);

				if (engine.GetProcess().IsInsideMainModule(customExec))
				{
					function.customExecClass = className;
					function.customExecOffset = customExec - moduleBase;
				}
			}

			for (const auto& property : nativeFunction.Properties())
			{
				const auto propertyFlags = property.PropertyFlags();

				const int arrayDim = property.ArrayDim();
				const int size = property.ElementSize() * std::max(arrayDim, 1);

				if (propertyFlags & returnParmFlag && !function.returnType)
				{
					function.returnType = TypeResolver::ResolveType(property);
					function.returnOffset = property.Offset();
					function.returnSize = size;
				}
				else if (propertyFlags & parmFlag)
				{
					function.parameters.push_back({ TypeResolver::ResolveType(property), property.Name(), propertyFlags, arrayDim, property.Offset(), size });
				}
			}

			if (!function.returnType)
				function.returnType = FieldType(false, PropertyKind::StructProperty, "void");

			functions.push_back(std::move(function));
		}

		return true;
	}

	bool GenerateStructOrClass(Engine& engine, const UStruct& object, std::vector<Reflection::Struct>& structures, int& textSize, int& containerSize, const DumpProgress& progress)
	{
		if (object.PropertiesSize() == 0)
			return false;

		const int propertiesSize = object.PropertiesSize();
		const int minAlignment = object.MinAlignment();
		const bool isScriptStruct = !object.IsA("Class");

		Reflection::Struct structure;
		structure.memoryAddress = object.Address();
		structure.size = isScriptStruct && minAlignment > 1 ? (propertiesSize + minAlignment - 1) / minAlignment * minAlignment : propertiesSize;
		structure.minAlignment = minAlignment;
		structure.maxSize = structure.size;
		structure.fullName = object.PathName();
		structure.cppName = TypeResolver::CppName(object);

		if (object.Super())
		{
			for (auto super = object.Super(); super; super = super.Super())
				structure.superNames.push_back(TypeResolver::CppName(super));

			structure.inherited = true;
		}

		int declarationIndex = 0;

		for (const auto& property : object.Properties())
		{
			if (progress.IsCancelled())
				return false;

			Reflection::Member member;
			member.declarationIndex = declarationIndex++;
			member.arrayDim = property.ArrayDim();
			member.size = property.ElementSize() * member.arrayDim;
			member.name = Reflection::MakeValidIdentifier(property.Name());

			if (member.size == 0)
			{
				Logger::Log(LogLevel::Debug, "CORE", "member %s size is 0! ", member.name.c_str());
				continue;
			}

			member.type = TypeResolver::ResolveType(property);
			member.offset = property.Offset();

			if (member.type.kind == PropertyKind::Unknown)
			{
				Logger::Log(LogLevel::Debug, "CORE", "Struct %s: %s at offset 0x%X has the unsupported type %s, writing it as bytes", structure.cppName.c_str(), member.name.c_str(), member.offset, member.type.name.c_str());

				member.type = FieldType(false, PropertyKind::Int8Property, std::string(Reflection::BasicTypes::UnsignedChar));
				member.arrayDim = member.size;
			}

			if (TypeResolver::WriteWidePointerAsBytes(member))
				Logger::Log(LogLevel::Debug, "CORE", "Struct %s: %s at offset 0x%X is a pointer of 0x%X bytes, writing it as bytes", structure.cppName.c_str(), member.name.c_str(), member.offset, member.size);

			if (member.type.kind == PropertyKind::TextProperty && textSize == 0)
				textSize = property.ElementSize();

			const bool isContainer = member.type.kind == PropertyKind::MapProperty || member.type.kind == PropertyKind::SetProperty;

			if (isContainer && containerSize == 0)
				containerSize = property.ElementSize();

			if (member.type.kind == PropertyKind::BoolProperty)
			{
				const auto boolProperty = property.As<BoolProperty>();

				if (TypeResolver::IsBitField(boolProperty))
				{
					member.isBit = true;
					member.bitOffset = TypeResolver::BitPosition(boolProperty.ByteMask());
				}
			}

			structure.definedMembers.push_back(std::move(member));
		}

		GenerateFunctions(engine, object, structure.functions, progress);
		structures.push_back(std::move(structure));

		return true;
	}

	bool GenerateEnum(const UEnum& object, std::vector<Reflection::Enum>& enums)
	{
		Reflection::Enum enumeration;
		enumeration.fullName = object.PathName();
		enumeration.memoryAddress = object.Address();

		const auto entries = object.Entries();

		if (entries.empty())
			return false;

		int64_t maximumValue = 0;

		for (size_t index = 0; index < entries.size(); index++)
		{
			auto [name, value] = entries[index];

			if (value > maximumValue && index != entries.size() - 1)
				maximumValue = value;

			std::ranges::replace(name, ':', '_');

			if (!name.ends_with("_MAX"))
				enumeration.members.emplace_back(std::move(name), value);
		}

		enumeration.type = EnumTypeForValue(static_cast<uint64_t>(maximumValue));
		enumeration.size = EnumSizeForType(enumeration.type);
		enumeration.cppName = object.NameString();

		enums.push_back(std::move(enumeration));

		return true;
	}

	int FindLevelActorsOffset(Engine& engine, Reflection::Database& database, const Reflection::Struct& level, const UClass& actorClass, const std::vector<uint64_t>& objectAddresses)
	{
		const std::unordered_set<uint64_t> knownObjects(objectAddresses.begin(), objectAddresses.end());

		uint64_t levelAddress = 0;

		for (const auto objectAddress : objectAddresses)
		{
			if (!objectAddress)
				continue;

			const UObject object(&engine, objectAddress);

			if (object.Class().Address() == level.memoryAddress && !EngineName::StartsWith(object.NameString(), "Default__"))
			{
				levelAddress = objectAddress;
				break;
			}
		}

		if (!levelAddress)
			return -1;

		const auto& process = engine.GetProcess();

		const auto* decryption = engine.GetDecryption();

		const auto readArray = [&process, decryption, levelAddress](const int offset)
		{
			const uint64_t headerAddress = levelAddress + static_cast<uint64_t>(offset);

			ArrayHeader header;
			process.Read(headerAddress, &header, sizeof(header));

			if (decryption)
				decryption->ApplyArray("ULevel.Actors", headerAddress, sizeof(header.data), header.data, header.count, header.capacity);

			return header;
		};

		const auto isPlausibleArray = [](const ArrayHeader& header) { return PointerValidation::IsPlausiblePointer(header.data) && header.count > 0 && header.count <= header.capacity && header.count <= maximumActorCount; };

		const auto isActorArray = [&](const int offset)
		{
			const auto header = readArray(offset);
			if (!isPlausibleArray(header))
				return false;

			const auto firstElement = process.Read<uint64_t>(header.data);
			if (!knownObjects.contains(firstElement))
				return false;

			return UObject(&engine, firstElement).IsA(actorClass);
		};

		const auto isAnyArray = [&](const int offset) { return isPlausibleArray(readArray(offset)); };

		const auto* urlStruct = database.FindStruct(std::string(urlFullName));
		const int searchStart = urlStruct ? engine.Offsets().object.record.size + urlStruct->size : 0x20;

		const auto owningWorld = std::ranges::find(level.definedMembers, std::string("OwningWorld"), &Reflection::Member::name);
		const int searchEnd = owningWorld != level.definedMembers.end() ? owningWorld->offset : 0x400;

		const std::array<std::pair<int, int>, 2> searchRanges{ {
			{ searchStart, searchEnd - 0x10 },
			{ 0x20, 0x3F8 },
		} };

		const std::array<std::function<bool(int)>, 2> matchers{ isActorArray, isAnyArray };

		for (const auto& isMatch : matchers)
		{
			for (const auto& [firstOffset, lastOffset] : searchRanges)
			{
				for (int offset = firstOffset; offset <= lastOffset; offset += 8)
				{
					if (isMatch(offset))
						return offset;
				}
			}
		}

		return -1;
	}

	void AddLevelActorsMember(Engine& engine, Reflection::Database& database, const std::vector<uint64_t>& objectAddresses)
	{
		auto* level = database.FindStruct(std::string(levelFullName));
		const auto* actor = database.FindStruct(std::string(actorFullName));

		if (!level || !actor)
		{
			Logger::Log(LogLevel::Warning, "CORE", "ULevel or AActor was not found; skipping ULevel::Actors");
			return;
		}

		const bool hasActors = std::ranges::any_of(level->definedMembers, [](const Reflection::Member& member) { return EngineName::Equals(member.name, "Actors"); });

		if (hasActors)
			return;

		const UClass actorClass(&engine, actor->memoryAddress);

		const int actorsOffset = FindLevelActorsOffset(engine, database, *level, actorClass, objectAddresses);
		if (actorsOffset < 0)
		{
			Logger::Log(LogLevel::Warning, "CORE", "Could not find ULevel::Actors");
			return;
		}

		Reflection::Member actors;
		actors.type = FieldType(true, PropertyKind::ArrayProperty, "TArray", { FieldType(true, PropertyKind::ObjectProperty, actor->cppName) });
		actors.name = "Actors";
		actors.offset = actorsOffset;
		actors.size = actorsArraySize;
		actors.arrayDim = 1;

		if (database.AddMember(*level, actors))
			Logger::Log(LogLevel::Info, "CORE", "Added ULevel::Actors at 0x%X", actorsOffset);
	}

	struct OwnedComponentsLayout
	{
		int offset = -1;
		int stride = 0;
	};

	std::pair<int, int> OwnedComponentsWindow(const Reflection::Struct& actor)
	{
		const auto memberOffset = [&actor](const std::string_view name)
		{
			const auto member = std::ranges::find_if(actor.definedMembers, [name](const Reflection::Member& candidate) { return EngineName::Equals(candidate.name, name); });

			return member != actor.definedMembers.end() ? member->offset : 0;
		};

		const int rootComponent = memberOffset("RootComponent");
		const int start = rootComponent ? rootComponent : memberOffset("OnEndPlay");
		const int end = std::max(memberOffset("InstanceComponents"), memberOffset("BlueprintCreatedComponents"));

		if (!start || start >= end)
			return { ownedComponentsDefaultStart, ownedComponentsDefaultEnd };

		return { start & ~7, end + ownedComponentsWindowTail };
	}

	bool HasFieldSpace(const Reflection::Struct& owner, const int offset, const int size)
	{
		if (offset <= 0 || offset > owner.size || owner.size - offset < size)
			return false;

		return std::ranges::none_of(owner.definedMembers, [&](const Reflection::Member& member)
		{
			if (member.missed)
				return false;

			const int end = member.offset + member.size * std::max(member.arrayDim, 1);

			return member.offset < offset + size && end > offset;
		});
	}

	OwnedComponentsLayout FindOwnedComponentsLayout(Engine& engine, const Reflection::Struct& actor, const UClass& actorClass, const UClass& componentClass, const std::vector<uint64_t>& objectAddresses, const bool hasCompactContainers)
	{
		const auto& process = engine.GetProcess();
		const std::unordered_set<uint64_t> knownObjects(objectAddresses.begin(), objectAddresses.end());

		std::vector<uint64_t> actors;
		std::vector<uint64_t> defaultActors;

		for (const auto objectAddress : objectAddresses)
		{
			if (actors.size() >= sampledActorCount)
				break;

			if (!objectAddress)
				continue;

			const UObject object(&engine, objectAddress);

			if (!object.IsA(actorClass))
				continue;

			if (!EngineName::StartsWith(object.NameString(), "Default__"))
				actors.push_back(objectAddress);
			else if (defaultActors.size() < sampledActorCount)
				defaultActors.push_back(objectAddress);
		}

		if (actors.empty())
			actors = std::move(defaultActors);

		const auto rootMember = std::ranges::find_if(actor.definedMembers, [](const Reflection::Member& member) { return EngineName::Equals(member.name, "RootComponent"); });
		const int rootOffset = rootMember != actor.definedMembers.end() ? rootMember->offset : -1;

		const auto isComponentOf = [&](const uint64_t candidate, const uint64_t owner)
		{
			if (!knownObjects.contains(candidate))
				return false;

			const UObject component(&engine, candidate);

			return component.Outer().Address() == owner && component.IsA(componentClass);
		};

		const auto [windowStart, windowEnd] = OwnedComponentsWindow(actor);

		std::map<std::pair<int, int>, int> votes;

		for (const auto actorAddress : actors)
		{
			uint64_t rootComponent = rootOffset >= 0 ? process.Read<uint64_t>(actorAddress + rootOffset) : 0;

			if (const auto* decryption = engine.GetDecryption(); decryption && rootOffset >= 0)
			{
				const auto rootBytes = std::span(reinterpret_cast<uint8_t*>(&rootComponent), sizeof(rootComponent));
				decryption->ApplyComponents("AActor.RootComponent", actorAddress + rootOffset, rootBytes, sizeof(rootComponent));
			}

			for (int offset = windowStart; offset < windowEnd; offset += 8)
			{
				ArrayHeader header;
				process.Read(actorAddress + offset, &header, sizeof(header));

				const bool isContainer = header.count >= 2 && header.count <= header.capacity && header.capacity <= maximumComponentCount;

				if (!isContainer || !PointerValidation::IsPlausiblePointer(header.data))
					continue;

				const int sampleCount = std::min(header.count, sampledComponentCount);

				for (const int stride : { ownedComponentsSetStride, ownedComponentsArrayStride })
				{
					const bool isSparseSet = stride == ownedComponentsSetStride;

					if (isSparseSet && hasCompactContainers)
						continue;

					if (!HasFieldSpace(actor, offset, isSparseSet ? Reflection::sparseContainerSize : actorsArraySize))
						continue;

					std::vector<uint8_t> elements(static_cast<size_t>(sampleCount) * stride);
					process.Read(header.data, elements.data(), elements.size());

					std::vector<uint64_t> components(static_cast<size_t>(sampleCount));

					for (size_t index = 0; index < components.size(); index++)
						std::memcpy(&components[index], elements.data() + index * stride, sizeof(uint64_t));

					if (rootComponent && !std::ranges::contains(components, rootComponent))
						continue;

					const bool allComponents = std::ranges::all_of(components, [&](const uint64_t component) { return isComponentOf(component, actorAddress); });

					if (allComponents)
					{
						votes[{ offset, stride }]++;
						break;
					}
				}
			}
		}

		if (votes.empty())
			return {};

		const auto best = std::ranges::max_element(votes, {}, &std::pair<const std::pair<int, int>, int>::second);

		return { best->first.first, best->first.second };
	}

	void AddActorOwnedComponentsMember(Engine& engine, Reflection::Database& database, const std::vector<uint64_t>& objectAddresses, const bool hasCompactContainers)
	{
		auto* actor = database.FindStruct(std::string(actorFullName));
		const auto* component = database.FindStruct(std::string(componentFullName));

		if (!actor || !component)
		{
			Logger::Log(LogLevel::Warning, "CORE", "AActor or UActorComponent was not found; skipping AActor::OwnedComponents");
			return;
		}

		const bool hasOwnedComponents = std::ranges::any_of(actor->definedMembers, [](const Reflection::Member& member) { return EngineName::Equals(member.name, "OwnedComponents"); });

		if (hasOwnedComponents)
			return;

		const UClass actorClass(&engine, actor->memoryAddress);
		const UClass componentClass(&engine, component->memoryAddress);

		const auto layout = FindOwnedComponentsLayout(engine, *actor, actorClass, componentClass, objectAddresses, hasCompactContainers);
		if (layout.offset < 0)
		{
			Logger::Log(LogLevel::Warning, "CORE", "Could not find AActor::OwnedComponents");
			return;
		}

		const bool isSparseSet = layout.stride == ownedComponentsSetStride;
		const bool isSet = isSparseSet || hasCompactContainers;
		const FieldType componentType(true, PropertyKind::ObjectProperty, component->cppName);

		Reflection::Member ownedComponents;
		ownedComponents.type = isSet ? FieldType(true, PropertyKind::SetProperty, "TSet", { componentType }) : FieldType(true, PropertyKind::ArrayProperty, "TArray", { componentType });
		ownedComponents.name = "OwnedComponents";
		ownedComponents.offset = layout.offset;
		ownedComponents.size = isSparseSet ? Reflection::sparseContainerSize : actorsArraySize;
		ownedComponents.arrayDim = 1;

		if (database.AddMember(*actor, ownedComponents))
			Logger::Log(LogLevel::Info, "CORE", "Added AActor::OwnedComponents (%s) at 0x%X", isSet ? "TSet" : "TArray", layout.offset);
	}

	void WarnAboutDuplicateEnums(const Reflection::Package& package, std::unordered_map<std::string, std::string>& usedNames)
	{
		for (const auto& enumeration : package.enums)
		{
			if (const auto found = usedNames.find(enumeration.cppName); found != usedNames.end())
				Logger::Log(LogLevel::Warning, "CORE", "Enum redefinitio in package %s! %s has already been defined in package %s", package.packageName.c_str(), enumeration.cppName.c_str(), found->second.c_str());

			usedNames.try_emplace(enumeration.cppName, package.packageName);
		}
	}
}

namespace PackageGenerator
{
	bool Generate(Engine& engine, Reflection::Database& database, DumpProgress& progress)
	{
		Logger::Log(LogLevel::Info, "ENGINECORE", "Caching all Packages...");

		auto& packages = database.Packages();

		if (!packages.empty())
		{
			progress.Begin(static_cast<int64_t>(packages.size()));
			progress.Finish();
			Logger::Log(LogLevel::Debug, "ENGINECORE", "Packages already got cached!");
			return true;
		}

		const auto objectAddresses = engine.Objects().ReadAllObjectAddresses();

		const EngineSnapshot snapshot(engine);

		if (!CacheNames(engine, objectAddresses, progress))
			return false;

		const auto structClass = engine.FindClass("Struct");
		const bool usesLowercaseStruct = structClass && structClass->NameString() == "struct";
		const std::string_view structClassName = usesLowercaseStruct ? "struct" : "Struct";

		Logger::Log(LogLevel::Debug, "ENGINECORE", "reading overriding structs....");
		Logger::Log(LogLevel::Debug, "ENGINECORE", "adding custom structs....");
		Logger::Log(LogLevel::Debug, "ENGINECORE", "adding overriding unknown members....");
		RegisterPredefinedStructs(database, engine.Offsets(), usesLowercaseStruct, ReadGameStructSizes(engine, objectAddresses, structClassName));

		progress.BeginPhase(2, static_cast<int64_t>(objectAddresses.size()));

		std::unordered_map<std::string, std::vector<UObject>> objectsByPackage;
		int structCount = 0;
		int enumCount = 0;

		for (const auto objectAddress : objectAddresses)
		{
			if (progress.IsCancelled())
				return false;

			progress.Advance();

			if (!objectAddress)
				continue;

			const UObject object(&engine, objectAddress);

			const bool isStruct = object.IsA(structClassName);
			const bool isEnum = object.IsA("Enum");

			structCount += isStruct;
			enumCount += isEnum;

			if (!isStruct && !isEnum)
				continue;

			objectsByPackage[TypeResolver::PackageName(object)].push_back(object);
		}

		if (structCount == 0)
			Logger::Log(LogLevel::Warning, "ENGINECORE", "WARN: No UStruct objects found");

		if (enumCount == 0)
			Logger::Log(LogLevel::Warning, "ENGINECORE", "WARN: No Enum objects found");

		progress.BeginPhase(3, static_cast<int64_t>(objectsByPackage.size()));
		Logger::Log(LogLevel::Info, "ENGINECORE", "Total packages: %zu", objectsByPackage.size());

		Reflection::Package basicType;
		basicType.index = 0;
		basicType.packageName = basicTypePackageName;

		for (const auto& structure : database.CustomStructs())
			(structure.isClass ? basicType.classes : basicType.structs).push_back(structure);

		for (const auto& enumeration : database.CustomEnums())
			basicType.enums.push_back(enumeration);

		packages.push_back(std::move(basicType));

		std::unordered_map<std::string, std::string> usedNames;
		auto& overridingStructs = database.OverridingStructs();

		int textSize = 0;
		int containerSize = 0;

		for (const auto& [packageName, objects] : objectsByPackage)
		{
			Reflection::Package package;
			package.packageName = packageName;

			for (const auto& object : objects)
			{
				if (progress.IsCancelled())
				{
					database.Clear();
					return false;
				}

				if (EngineName::StartsWith(object.NameString(), "Default__"))
					continue;

				const bool isClass = object.IsA("Class");

				if (isClass || object.IsA("ScriptStruct"))
				{
					auto& structures = isClass ? package.classes : package.structs;
					const char* naming = isClass ? "Class" : "Struct";
					const auto cppName = TypeResolver::CppName(object);

					if (const auto overriding = overridingStructs.find(object.PathName()); overriding != overridingStructs.end())
					{
						Logger::Log(LogLevel::Debug, "CORE", "%s %s is predefined!", naming, cppName.c_str());

						if (EngineName::Equals(overriding->second.cppName, cppName))
						{
							overriding->second.memoryAddress = object.Address();
							structures.push_back(overriding->second);

							auto& generated = structures.back();
							generated.isClass = isClass;

							GenerateFunctions(engine, object.As<UStruct>(), generated.functions, progress);

							Logger::Log(LogLevel::Info, "CORE", "Total member count: %zu | Function count: %zu", generated.cookedMembers.size(), generated.functions.size());
							continue;
						}
					}

					if (progress.IsCancelled())
					{
						database.Clear();
						return false;
					}

					Logger::Log(LogLevel::Info, "CORE", "Generating %s %s::%s", naming, package.packageName.c_str(), cppName.c_str());

					if (!GenerateStructOrClass(engine, object.As<UStruct>(), structures, textSize, containerSize, progress))
						continue;

					auto& generated = structures.back();
					generated.isClass = isClass;

					Logger::Log(LogLevel::Info, "CORE", "Total member count: %zu | Function count: %zu", generated.definedMembers.size(), generated.functions.size());
				}
				else if (object.IsA("Enum"))
				{
					Logger::Log(LogLevel::Info, "CORE", "Generating Enum %s", TypeResolver::CppName(object).c_str());
					GenerateEnum(object.As<UEnum>(), package.enums);
				}
			}

			WarnAboutDuplicateEnums(package, usedNames);

			packages.push_back(std::move(package));
			progress.Advance();
		}

		if (progress.IsCancelled())
		{
			database.Clear();
			return false;
		}

		if (textSize > 0)
			ApplyTextSize(packages.front(), textSize);

		const bool hasCompactContainers = containerSize == Reflection::compactContainerSize;

		if (hasCompactContainers)
			ApplyCompactContainers(packages.front());

		std::ranges::sort(packages, Reflection::Package::Compare);

		AddLevelActorsMember(engine, database, objectAddresses);
		AddActorOwnedComponentsMember(engine, database, objectAddresses, hasCompactContainers);

		database.Finish();

		if (const auto* decryption = engine.GetDecryption(); decryption && decryption->HasExecHooks())
			LogCustomExecs(packages);

		progress.Finish();
		Logger::Log(LogLevel::Info, "ENGINECORE", "Done generating packages!");

		return true;
	}
}
