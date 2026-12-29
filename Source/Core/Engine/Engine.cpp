#include "Core/Engine/Engine.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Detection/LayoutDetection.hpp"
#include "Core/Detection/MemberDetection.hpp"
#include "Core/Detection/NameFlagsDetection.hpp"
#include "Core/Detection/ObjectArrayDetection.hpp"
#include "Core/Detection/VersionDetection.hpp"
#include "Core/Dump/DumpProgress.hpp"
#include "Core/Detection/ProcessEventDetection.hpp"
#include "Core/Objects/UClass.hpp"
#include "Core/System/PatternScanner.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <iterator>
#include <optional>
#include <set>
#include <vector>

Engine::Engine(const Process& process, EngineConfig config, MemberOffsets offsets, NamePool names, ObjectArray objects)
	: process(process), config(std::move(config)), offsets(std::make_shared<MemberOffsets>(std::move(offsets))), names(std::move(names)), objects(std::move(objects))
{
}

std::optional<Module> Engine::OffsetModule(const Process& process, const OffsetLocation& offset)
{
	if (offset.module.empty())
		return process.MainModule();

	auto module = process.FindModule(offset.module);
	if (!module)
		Logger::Log(LogLevel::Error, "ENGINE", "%s: the module %s isn't loaded in the game", offset.name.c_str(), offset.module.c_str());

	return module;
}

std::optional<uint64_t> Engine::ResolveOffset(const Process& process, const OffsetLocation& offset)
{
	const auto module = OffsetModule(process, offset);
	if (!module)
		return std::nullopt;

	if (offset.rva)
		return module->baseAddress + offset.rva;

	if (offset.signature.empty())
		return std::nullopt;

	const auto pattern = BytePattern::Parse(offset.signature);
	if (!pattern)
	{
		Logger::Log(LogLevel::Error, "ENGINE", "%s: \"%s\" isn't a valid signature", offset.name.c_str(), offset.signature.c_str());
		return std::nullopt;
	}

	const PatternScanner scanner(process, *module);

	const auto match = scanner.Find(*pattern);
	if (!match)
	{
		Logger::Log(LogLevel::Error, "ENGINE", "%s: the signature wasn't found in %s", offset.name.c_str(), module->name.c_str());
		return std::nullopt;
	}

	const auto address = offset.resolve == OffsetResolve::Direct ? match : scanner.FollowRelative(*match, offset.displacementOffset, offset.instructionSize);
	if (!address)
		return std::nullopt;

	return *address + offset.add - offset.sub;
}

uint64_t Engine::ResolveRva(const EngineConfig& config, const Process* process, const std::string& offsetName)
{
	const auto* offset = config.FindOffset(offsetName);
	if (!offset)
		return 0;

	if (!process)
		return offset->rva;

	const auto module = OffsetModule(*process, *offset);
	if (!module)
		return 0;

	const auto address = ResolveOffset(*process, *offset);
	if (!address)
		return 0;

	return *address - module->baseAddress;
}

bool Engine::IsOffsetSet(const EngineConfig& config, const std::string& name)
{
	const auto* offset = config.FindOffset(name);

	return offset && offset->IsSet();
}

std::optional<uint64_t> Engine::ResolveGlobal(const Process& process, const EngineConfig& config, const std::string& name, const DecryptionPoint point, const Decryption* decryption)
{
	const auto* offset = config.FindOffset(name);
	if (!offset || !offset->IsSet())
		return std::nullopt;

	const auto location = ResolveOffset(process, *offset);
	if (!location)
		return std::nullopt;

	return decryption ? decryption->Apply(point, *location, *location) : *location;
}

std::unique_ptr<Engine> Engine::Copy() const
{
	return std::unique_ptr<Engine>(new Engine(*this));
}

std::expected<std::unique_ptr<Engine>, std::string> Engine::Create(const Process& process, EngineConfig config, std::shared_ptr<Decryption> decryption, std::optional<OffsetFinder::GlobalsSearch> providerSearch, EngineSetup* setup)
{
	const ProviderPageHold pageHold(process);

	const auto beginStep = [setup, &config](const char* step)
	{
		DumpProgress::ReportStep(step);

		if (!setup)
			return;

		setup->config = config;
		setup->step = step;
	};

	beginStep("Finding GNames and GObjects");

	const bool missesGlobals = !IsOffsetSet(config, "GNames") || !IsOffsetSet(config, "GObjects");

	if (!providerSearch && missesGlobals && !(config.autoVersion && config.detectionDone))
		providerSearch = OffsetFinder::FindOnProvider(process, config, decryption.get());

	const bool reuseDetection = config.autoVersion && config.detectionDone;

	const bool versionKnown = setup && setup->versionDetected;

	if (config.autoVersion && !reuseDetection && !versionKnown)
	{
		DumpProgress::ReportStep("Finding the engine version");

		const auto version = providerSearch && providerSearch->version ? std::expected<EngineVersion, std::string>(*providerSearch->version) : VersionDetection::Run(process);

		config.versionFound = version.has_value();

		if (!version)
		{
			Logger::Log(LogLevel::Info, "DETECTION", "%s Layouts and member offsets are read from the game.", version.error().c_str());
		}
		else if (*version != config.version)
		{
			config.version = *version;
			config.features.fieldProperties = config.version >= EngineVersion::UE4_25;

			if (config.detectNamePool)
				config.namePool = NamePoolLayout::Default(config.version, config.features.casePreservingName);

			if (config.detectObjectArray)
			{
				const auto pointerXorKey = config.objectArray.pointerXorKey;

				config.objectArray = ObjectArrayLayout::Default(config.version, config.features.stats);
				config.objectArray.pointerXorKey = pointerXorKey;
			}
		}

		if (version)
			Logger::Log(LogLevel::Info, "DETECTION", "Detected Unreal Engine %s in the game", std::string(EngineVersionName(config.version)).c_str());
	}

	if (setup)
		setup->versionDetected = true;

	std::vector<OffsetFinder::FoundOffset> foundOffsets;

	if (providerSearch)
	{
		for (const auto& found : providerSearch->found)
		{
			if (IsOffsetSet(config, found.name))
				continue;

			Logger::Log(LogLevel::Info, "FINDER", "Found %s at RVA 0x%llX (%s), searched by the memory provider", found.name.c_str(), static_cast<unsigned long long>(found.rva), found.method.c_str());

			OffsetFinder::Apply(config, found);
			foundOffsets.push_back(found);
		}
	}

	if (DumpProgress::IsCurrentCancelled())
		return std::unexpected("The dump was cancelled.");

	const bool findGNames = !IsOffsetSet(config, "GNames") && !config.IsOffsetIgnored("GNames");
	const bool findGObjects = !IsOffsetSet(config, "GObjects") && !config.IsOffsetIgnored("GObjects");

	if (findGNames || findGObjects)
	{
		const auto knownGNames = ResolveGlobal(process, config, "GNames", DecryptionPoint::GNamesAddress, decryption.get()).value_or(0);
		const auto knownGObjects = ResolveGlobal(process, config, "GObjects", DecryptionPoint::GObjectsAddress, decryption.get()).value_or(0);

		auto search = OffsetFinder::FindGlobals(process, decryption.get(), findGNames, findGObjects, knownGNames, knownGObjects);

		for (auto& found : search.found)
		{
			Logger::Log(LogLevel::Info, "FINDER", "Found %s at RVA 0x%llX (%s)", found.name.c_str(), static_cast<unsigned long long>(found.rva), found.method.c_str());

			OffsetFinder::Apply(config, found);
			foundOffsets.push_back(std::move(found));
		}

		if (!search.failures.empty())
		{
			std::string failures;

			for (const auto& failure : search.failures)
				failures += (failures.empty() ? "" : "; ") + failure;

			beginStep("Finding GNames and GObjects");

			return std::unexpected(std::format("Not set in the engine config and not found: {}.", failures));
		}
	}

	const auto gNames = ResolveGlobal(process, config, "GNames", DecryptionPoint::GNamesAddress, decryption.get());
	if (!gNames)
		return std::unexpected("GNames couldn't be resolved.");

	const auto gObjects = ResolveGlobal(process, config, "GObjects", DecryptionPoint::GObjectsAddress, decryption.get());
	if (!gObjects)
		return std::unexpected("GObjects couldn't be resolved.");

	Logger::Log(LogLevel::Info, "ENGINE", "GNames at 0x%llX, GObjects at 0x%llX", static_cast<unsigned long long>(*gNames), static_cast<unsigned long long>(*gObjects));

	if (DumpProgress::IsCurrentCancelled())
		return std::unexpected("The dump was cancelled.");

	beginStep("Reading the layout of the name table and the object list");

	OffsetFinder::UpdatePointerXorKey(process, *gObjects, config, decryption.get());

	std::string detectionSummary = "Layouts and member offsets from the engine config.";

	if (!reuseDetection)
	{
		auto layoutSummary = LayoutDetection::Run(process, *gNames, *gObjects, config, decryption.get());
		if (!layoutSummary)
			return std::unexpected(layoutSummary.error());

		detectionSummary = std::move(*layoutSummary);
	}

	if (config.autoVersion && !reuseDetection)
		config.measuredMemberOffsets.clear();

	auto offsets = MemberOffsets::Compute(config);

	const auto unknownOverrides = offsets.ApplyOverrides(config.memberOffsetOverrides);

	if (!unknownOverrides.empty())
	{
		std::string names;

		for (const auto& name : unknownOverrides)
			names += (names.empty() ? "" : ", ") + name;

		Logger::Log(LogLevel::Warning, "ENGINE", "Ignored member offsets the dumper doesn't use or know: %s", names.c_str());
	}

	const int layoutNameOffset = offsets.object.namePrivate;

	auto objects = ObjectArray::Read(process, *gObjects, config.objectArray, decryption.get());
	if (!objects)
		return std::unexpected(objects.error());

	std::optional<NamePool> names;
	names.emplace(process, *gNames, config.namePool, config.features.casePreservingName, decryption.get(), config.nameMapEntries);

	std::map<std::string, int> measuredMembers;
	std::vector<std::string> notFoundMembers;
	std::set<std::string> skippedMembers;

	for (const auto& [memberPath, value] : config.memberOffsetOverrides)
		skippedMembers.insert(memberPath);

	std::set<std::string> hookedMembers;

	if (decryption)
		std::ranges::copy(decryption->HookNames(), std::inserter(hookedMembers, hookedMembers.end()));

	if (DumpProgress::IsCurrentCancelled())
		return std::unexpected("The dump was cancelled.");

	if (config.autoVersion && !reuseDetection)
	{
		DumpProgress::ReportStep("Finding member offsets");

		skippedMembers.merge(hookedMembers);

		if (decryption)
			static_cast<void>(decryption->Bind(offsets));

		const auto objectAddresses = objects->ReadAllObjectAddresses();

		auto detection = MemberDetection::Run(process, objectAddresses, *names, config.features.fieldProperties, skippedMembers, offsets, decryption.get());

		auto detectedMajor = detection.doubleVectors ? std::optional(*detection.doubleVectors ? EngineVersion::UE5_00 : EngineVersion::UE4_27) : std::nullopt;

		if (detection.fieldClassVtable)
			detectedMajor = EngineVersion::UE5_08;
		else if (detection.separateEnumValues && *detection.separateEnumValues)
			detectedMajor = EngineVersion::UE5_07;

		const bool layoutAhead = detectedMajor && *detectedMajor >= EngineVersion::UE5_07 && config.version < *detectedMajor;
		const bool majorDiffers = !config.versionFound && detectedMajor && ((*detectedMajor >= EngineVersion::UE5_00) != (config.version >= EngineVersion::UE5_00) || layoutAhead);
		const bool familyDiffers = detection.objectsRecognized && detection.usesFieldProperties != config.features.fieldProperties;

		if (majorDiffers || familyDiffers)
		{
			if (majorDiffers)
				config.version = *detectedMajor;

			config.features.fieldProperties = detection.usesFieldProperties;

			offsets = MemberOffsets::Compute(config);
			offsets.ApplyOverrides(config.memberOffsetOverrides);

			detection = MemberDetection::Run(process, objectAddresses, *names, config.features.fieldProperties, skippedMembers, offsets, decryption.get());
		}

		const auto measuredName = detection.measured.find("UObject.NamePrivate");
		const bool nameMoved = detection.objectsRecognized && measuredName != detection.measured.end() && measuredName->second != layoutNameOffset;

		if (config.detectNamePool && nameMoved)
		{
			const auto previousFeatures = config.features;
			const auto sampledObjects = ObjectArrayDetection::SampleObjects(process, *gObjects, config.objectArray, decryption.get());

			NameFlagsDetection::DetectNameFlags(process, sampledObjects, measuredName->second, config);

			const bool flagsChanged = config.features.casePreservingName != previousFeatures.casePreservingName || config.features.outlineNumber != previousFeatures.outlineNumber;

			if (flagsChanged)
			{
				offsets = MemberOffsets::Compute(config);
				offsets.ApplyOverrides(config.memberOffsetOverrides);

				names.emplace(process, *gNames, config.namePool, config.features.casePreservingName, decryption.get(), config.nameMapEntries);

				detection = MemberDetection::Run(process, objectAddresses, *names, config.features.fieldProperties, skippedMembers, offsets, decryption.get());

				const auto flagsSummary =
					std::format("FName rechecked at UObject +0x{:X}: case preserving {}, outline number {}.", measuredName->second, config.features.casePreservingName ? "on" : "off", config.features.outlineNumber ? "on" : "off");

				Logger::Log(LogLevel::Info, "DETECTION", "%s", flagsSummary.c_str());
				detectionSummary += " " + flagsSummary;
			}
		}

		if (detection.objectsRecognized)
		{
			auto familySummary = std::format("Properties are {}.", detection.usesFieldProperties ? "FFields" : "UObjects");

			if (!config.versionFound && detection.fieldClassVtable)
				familySummary += " FFieldClass starts with a vtable, so the game is Unreal Engine 5.8 or newer.";
			else if (!config.versionFound && detection.separateEnumValues && *detection.separateEnumValues)
				familySummary += " UEnum keeps its names and values apart, so the game is Unreal Engine 5.7 or newer.";
			else if (!config.versionFound && detection.doubleVectors)
				familySummary += *detection.doubleVectors ? " FVector uses doubles, so the game is Unreal Engine 5." : " FVector uses floats, so the game is Unreal Engine 4.";

			Logger::Log(LogLevel::Info, "DETECTION", "%s", familySummary.c_str());
			detectionSummary += " " + familySummary;
		}

		if (!detection.objectsRecognized)
		{
			const std::string summary = "Member offsets: not found, the object array doesn't hold UObjects. Check GObjects.";

			Logger::Log(LogLevel::Warning, "DETECTION", "%s", summary.c_str());
			detectionSummary += " " + summary;
		}
		else
		{
			if (detection.shortPropertySizes && *detection.shortPropertySizes != config.features.shortPropertySizes)
			{
				config.features.shortPropertySizes = *detection.shortPropertySizes;

				const std::string sizesSummary = config.features.shortPropertySizes ? "Property ArrayDim and ElementSize are 16-bit." : "Property ArrayDim and ElementSize are 32-bit.";

				Logger::Log(LogLevel::Info, "DETECTION", "%s", sizesSummary.c_str());
				detectionSummary += " " + sizesSummary;
			}

			config.measuredMemberOffsets = detection.changed;
			config.detectionDone = true;
			measuredMembers = detection.measured;
			notFoundMembers = detection.notFound;

			std::string notFoundText;

			for (const auto& memberPath : detection.notFound)
				notFoundText += (notFoundText.empty() ? "" : ", ") + memberPath;

			const auto summary = notFoundText.empty() ? std::format("Member offsets: {} found.", detection.measured.size()) : std::format("Member offsets: {} found, missing: {}.", detection.measured.size(), notFoundText);

			Logger::Log(notFoundText.empty() ? LogLevel::Info : LogLevel::Warning, "DETECTION", "%s", summary.c_str());

			detectionSummary += " " + summary;
		}
	}

	names->ClearCache();

	std::unique_ptr<Engine> engine(new Engine(process, std::move(config), std::move(offsets), std::move(*names), std::move(*objects)));

	if (decryption)
	{
		const auto unknownHooks = decryption->Bind(*engine->offsets);

		if (!unknownHooks.empty())
		{
			std::string hookNames;

			for (const auto& name : unknownHooks)
				hookNames += (hookNames.empty() ? "" : ", ") + name;

			Logger::Log(LogLevel::Info, "ENGINE", "Decryption hooks on fields the dumper doesn't read itself, only used in the MDK: %s", hookNames.c_str());
		}

		engine->decryption = std::move(decryption);
	}

	if (reuseDetection && !engine->HasCorePackage())
	{
		Logger::Log(LogLevel::Info, "DETECTION", "The engine config's layouts don't match the game anymore, detecting them again");

		engine->config.detectionDone = false;
		return Create(process, std::move(engine->config), std::move(engine->decryption));
	}

	engine->detectionSummary = std::move(detectionSummary);
	engine->measuredMembers = std::move(measuredMembers);
	engine->notFoundMembers = std::move(notFoundMembers);
	engine->processEventIndex = engine->config.processEventIndex;

	if (DumpProgress::IsCurrentCancelled())
		return std::unexpected("The dump was cancelled.");

	if (engine->processEventIndex < 0 && !reuseDetection)
	{
		DumpProgress::ReportStep("Finding ProcessEvent");
		engine->processEventIndex = ProcessEventDetection::FindIndex(*engine).value_or(-1);
	}

	auto& engineConfig = engine->config;

	OffsetFinder::GlobalsSearch engineSearch;

	const auto failedOnProvider = [&providerSearch](const std::string_view name)
	{ return providerSearch && std::ranges::any_of(providerSearch->failures, [name](const std::string& failure) { return failure.starts_with(std::string(name) + ":"); }); };

	if (providerSearch)
		engineSearch.failures = providerSearch->failures;

	if (!reuseDetection && !IsOffsetSet(engineConfig, "ProcessEvent") && !engineConfig.IsOffsetIgnored("ProcessEvent") && !failedOnProvider("ProcessEvent"))
	{
		const auto function = ProcessEventDetection::FunctionAt(*engine, engine->processEventIndex);

		if (function)
			engineSearch.found.push_back(OffsetFinder::FoundAt(process, "ProcessEvent", *function, std::format("UObject vtable index 0x{:X}", engine->processEventIndex), engine->processEventIndex));
		else
			engineSearch.failures.emplace_back("ProcessEvent: its UObject vtable index wasn't found");
	}

	const bool findGWorld = !reuseDetection && !IsOffsetSet(engineConfig, "GWorld") && !engineConfig.IsOffsetIgnored("GWorld") && !failedOnProvider("GWorld");
	const bool findGEngine = !reuseDetection && !IsOffsetSet(engineConfig, "GEngine") && !engineConfig.IsOffsetIgnored("GEngine") && !failedOnProvider("GEngine");
	const bool findDrawTransition = !reuseDetection && !engineConfig.IsOffsetIgnored("DrawTransition") && !failedOnProvider("DrawTransition") && (!IsOffsetSet(engineConfig, "DrawTransition") || engineConfig.drawTransitionIndex < 0);

	const bool findWorldSignificanceManagers = !reuseDetection && !IsOffsetSet(engineConfig, "WorldSignificanceManagers") && !engineConfig.IsOffsetIgnored("WorldSignificanceManagers") && !failedOnProvider("WorldSignificanceManagers");

	if (DumpProgress::IsCurrentCancelled())
		return std::unexpected("The dump was cancelled.");

	auto offsetsSearch = OffsetFinder::FindEngineOffsets(*engine, findGWorld, findGEngine, findDrawTransition, findWorldSignificanceManagers);

	std::ranges::move(offsetsSearch.found, std::back_inserter(engineSearch.found));
	std::ranges::move(offsetsSearch.failures, std::back_inserter(engineSearch.failures));

	for (auto& found : engineSearch.found)
	{
		Logger::Log(LogLevel::Info, "FINDER", "Found %s at RVA 0x%llX (%s)", found.name.c_str(), static_cast<unsigned long long>(found.rva), found.method.c_str());

		OffsetFinder::Apply(engineConfig, found);
		foundOffsets.push_back(std::move(found));
	}

	for (const auto& failure : engineSearch.failures)
		Logger::Log(LogLevel::Warning, "FINDER", "Not found: %s", failure.c_str());

	engine->foundOffsets = std::move(foundOffsets);
	engine->offsetFailures = std::move(engineSearch.failures);

	return engine;
}

FName Engine::ReadName(const uint64_t address) const
{
	std::vector<uint8_t> nameBytes(static_cast<size_t>(offsets->name.record.size));
	process.Read(address, nameBytes.data(), nameBytes.size());

	return DecodeName(nameBytes.data(), address);
}

FName Engine::ReadName(const uint64_t objectAddress, const int& offset) const
{
	const uint64_t nameAddress = objectAddress + offset;

	std::vector<uint8_t> nameBytes(std::max(static_cast<size_t>(offsets->name.record.size), sizeof(uint64_t)));
	process.Read(nameAddress, nameBytes.data(), nameBytes.size());

	if (decryption)
	{
		uint64_t rawName = 0;
		std::memcpy(&rawName, nameBytes.data(), sizeof(rawName));

		rawName = decryption->ApplyMember(offset, rawName, nameAddress);
		std::memcpy(nameBytes.data(), &rawName, sizeof(rawName));
	}

	return DecodeName(nameBytes.data(), nameAddress);
}

FName Engine::DecodeName(const uint8_t* bytes, const uint64_t address) const
{
	auto name = FName::Decode(bytes, offsets->name);

	if (!decryption)
		return name;

	const auto& nameOffsets = offsets->name;

	if (nameOffsets.comparisonIndex >= 0)
		name.comparisonIndex = decryption->ApplyMember(nameOffsets.comparisonIndex, name.comparisonIndex, address + nameOffsets.comparisonIndex);

	if (nameOffsets.number >= 0)
		name.number = decryption->ApplyMember(nameOffsets.number, name.number, address + nameOffsets.number);

	if (nameOffsets.displayIndex >= 0)
		name.displayIndex = decryption->ApplyMember(nameOffsets.displayIndex, name.displayIndex, address + nameOffsets.displayIndex);
	else
		name.displayIndex = name.comparisonIndex;

	return name;
}

std::vector<uint64_t> Engine::ReadObjectAddresses()
{
	constexpr size_t objectHeaderSize = 0x40;

	objects.Refresh();

	auto objectAddresses = objects.ReadAllObjectAddresses();
	process.Prefetch(objectAddresses, objectHeaderSize);

	return objectAddresses;
}

UObject Engine::ObjectAt(const int32_t index)
{
	return UObject(this, objects.ObjectAddress(index));
}

void Engine::ForEachObject(const std::function<void(const UObject& object)>& visit)
{
	for (const auto objectAddress : ReadObjectAddresses())
	{
		if (objectAddress)
			visit(UObject(this, objectAddress));
	}
}

std::vector<UObject> Engine::FindObjectsNamed(const std::string_view name)
{
	const EngineSnapshot snapshot(*this);

	std::vector<UObject> found;

	for (const auto objectAddress : ReadObjectAddresses())
	{
		const UObject object(this, objectAddress);

		if (objectAddress && EngineName::Equals(object.NameString(), name))
			found.push_back(object);
	}

	return found;
}

bool Engine::HasCorePackage()
{
	constexpr std::string_view corePackageName = "/Script/CoreUObject";

	const auto firstName = names.ToString(ReadName(objects.ObjectAddress(0), offsets->object.namePrivate));

	return EngineName::Equals(firstName, corePackageName) || !FindObjectsNamed(corePackageName).empty();
}

std::optional<UObject> Engine::FindObject(const std::string_view fullName)
{
	const auto lastDot = fullName.rfind('.');
	const auto name = lastDot != std::string_view::npos ? fullName.substr(lastDot + 1) : fullName.substr(fullName.find(' ') + 1);

	for (const auto& object : FindObjectsNamed(name))
	{
		if (EngineName::Equals(object.FullName(), fullName))
			return object;
	}

	return std::nullopt;
}

std::optional<UClass> Engine::FindClass(const std::string_view className)
{
	for (const auto objectAddress : ReadObjectAddresses())
	{
		const UObject object(this, objectAddress);

		if (!objectAddress || !EngineName::Equals(object.NameString(), className))
			continue;

		if (EngineName::Equals(object.Class().NameString(), "Class"))
			return object.As<UClass>();
	}

	return std::nullopt;
}

EngineSnapshot::EngineSnapshot(const Engine& engine) : engine(engine)
{
	engine.GetProcess().BeginReadCache();
	engine.GetProcess().HoldProviderPages();

	if (const auto* decryption = engine.GetDecryption())
		decryption->BeginMemoizing();
}

EngineSnapshot::~EngineSnapshot()
{
	if (const auto* decryption = engine.GetDecryption())
		decryption->EndMemoizing();

	engine.GetProcess().ReleaseProviderPages();
	engine.GetProcess().EndReadCache();
}
