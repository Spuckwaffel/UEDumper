#include "Apps/Desktop/Windows/EngineConfigDialog.hpp"

#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/Windows/ScriptWindow.hpp"
#include "Apps/Desktop/Windows/WindowHelpers.hpp"
#include "Core/Dump/DumpProgress.hpp"
#include "Core/Detection/OffsetFinder.hpp"
#include "Core/Layout/MemberOffsets.hpp"
#include "Core/System/BytePattern.hpp"
#include "Script/DecryptionScript.hpp"

#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/StringUtilities.h>

#include <charconv>
#include <chrono>
#include <format>
#include <future>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	struct MemberRow
	{
		Rml::String member;
		Rml::String game;
	};

	constexpr std::string_view autoVersionName = "Auto";

	std::vector<Rml::String> versionNames;
	Rml::String versionName;
	Rml::String gObjectsText;
	Rml::String gNamesText;
	Rml::String gWorldText;
	Rml::String gEngineText;
	Rml::String worldSignificanceManagersText;
	Rml::String processEventText;
	Rml::String processEventIndexText;
	Rml::String drawTransitionText;
	Rml::String drawTransitionIndexText;
	Rml::String gObjectsModuleText;
	Rml::String gNamesModuleText;
	Rml::String gWorldModuleText;
	Rml::String gEngineModuleText;
	Rml::String worldSignificanceManagersModuleText;
	Rml::String processEventModuleText;
	Rml::String drawTransitionModuleText;
	Rml::String decryptionScriptText;
	bool detectObjectArray = true;
	bool detectNamePool = true;
	bool casePreservingName = false;
	bool outlineNumber = false;
	Rml::String errorText;
	bool finding = false;
	Rml::String findStatus;
	DumpProgress findProgress;
	bool findFailed = false;
	std::future<OffsetFinder::GlobalsSearch> findJob;
	std::optional<EngineConfig> searchedConfig;
	std::map<std::string, int> measuredMembers;
	std::set<std::string> foundMembers;
	std::optional<uint64_t> foundPointerXorKey;
	std::vector<MemberRow> memberRows;
	Rml::String memberCaption;

	Rml::String OffsetText(const OffsetLocation* offset)
	{
		if (!offset)
			return {};

		if (!offset->signature.empty())
			return offset->signature;

		return offset->rva ? std::format("0x{:X}", offset->rva) : Rml::String();
	}

	std::optional<OffsetLocation> ParseOffset(const std::string& name, const Rml::String& text, std::string& error)
	{
		const auto trimmed = Rml::StringUtilities::StripWhitespace(text);

		OffsetLocation offset;
		offset.name = name;

		const bool isSignature = trimmed.find_first_of(" ?") != Rml::String::npos;

		if (isSignature)
		{
			const auto pattern = BytePattern::Parse(trimmed);

			if (!pattern)
			{
				error = name + " isn't a valid byte signature.";
				return std::nullopt;
			}

			offset.signature = pattern->ToString();
			return offset;
		}

		std::string_view digits = trimmed;

		if (digits.starts_with("0x") || digits.starts_with("0X"))
			digits.remove_prefix(2);

		const auto [end, parseError] = std::from_chars(digits.data(), digits.data() + digits.size(), offset.rva, 16);

		if (digits.empty() || parseError != std::errc() || end != digits.data() + digits.size())
		{
			error = name + " has to be a hexadecimal RVA or a byte signature.";
			return std::nullopt;
		}

		return offset;
	}

	std::vector<std::string> MemberOrder(const EngineConfig& config)
	{
		std::vector<std::string> memberPaths;

		MemberOffsets::Compute(config).ForEach([&memberPaths](const std::string_view className, const std::string_view memberName, const int&) { memberPaths.push_back(std::format("{}.{}", className, memberName)); });

		return memberPaths;
	}

	void FillMemberRows(const std::map<std::string, int>& gameValues, const std::vector<std::string>& memberOrder)
	{
		memberRows.clear();

		for (const auto& memberPath : memberOrder)
		{
			const auto game = gameValues.find(memberPath);

			if (game != gameValues.end())
				memberRows.push_back({ memberPath, game->second >= 0 ? std::format("0x{:X}", game->second) : std::string("unknown") });
		}
	}

	std::string PresetCaption(const EngineVersion version)
	{
		return std::format("Not searched for: the {} layout is used as set. Pick Auto as the engine version to find them in the game.", EngineVersionName(version));
	}

	Rml::String OffsetPlaceholder(const std::string& name)
	{
		return Session::Config().IsOffsetIgnored(name) ? "Ignored in the config" : "Searched when dumping";
	}

	Rml::String IndexText(const int index)
	{
		return index >= 0 ? std::format("0x{:X}", index) : Rml::String();
	}

	std::optional<int> ParseIndex(const std::string& name, const Rml::String& text, std::string& error)
	{
		const auto trimmed = Rml::StringUtilities::StripWhitespace(text);

		std::string_view digits = trimmed;

		if (digits.empty())
			return -1;

		int base = 10;

		if (digits.starts_with("0x") || digits.starts_with("0X"))
		{
			digits.remove_prefix(2);
			base = 16;
		}

		int index = 0;

		const auto [end, parseError] = std::from_chars(digits.data(), digits.data() + digits.size(), index, base);

		if (digits.empty() || parseError != std::errc() || end != digits.data() + digits.size() || index < 0)
		{
			error = name + " index has to be a vtable index, such as 0x44, or empty to find it.";
			return std::nullopt;
		}

		return index;
	}

	Rml::String* IndexField(const std::string& name)
	{
		if (name == "ProcessEvent")
			return &processEventIndexText;

		if (name == "DrawTransition")
			return &drawTransitionIndexText;

		return nullptr;
	}

	Rml::String* OffsetField(const std::string& name)
	{
		if (name == "GObjects")
			return &gObjectsText;

		if (name == "GNames")
			return &gNamesText;

		if (name == "GWorld")
			return &gWorldText;

		if (name == "GEngine")
			return &gEngineText;

		if (name == "WorldSignificanceManagers")
			return &worldSignificanceManagersText;

		if (name == "ProcessEvent")
			return &processEventText;

		if (name == "DrawTransition")
			return &drawTransitionText;

		return nullptr;
	}

	Rml::String* ModuleField(const std::string& name)
	{
		if (name == "GObjects")
			return &gObjectsModuleText;

		if (name == "GNames")
			return &gNamesModuleText;

		if (name == "GWorld")
			return &gWorldModuleText;

		if (name == "GEngine")
			return &gEngineModuleText;

		if (name == "WorldSignificanceManagers")
			return &worldSignificanceManagersModuleText;

		if (name == "ProcessEvent")
			return &processEventModuleText;

		if (name == "DrawTransition")
			return &drawTransitionModuleText;

		return nullptr;
	}

	Rml::String ModuleText(const OffsetLocation* offset)
	{
		return offset ? offset->module : Rml::String();
	}

	std::optional<EngineConfig> BuildConfig()
	{
		auto config = Session::Config();

		const bool autoVersion = versionName == autoVersionName;
		const auto version = autoVersion ? std::optional(config.version) : ParseEngineVersion(versionName);

		if (!version)
		{
			errorText = "Pick an engine version.";
			return std::nullopt;
		}

		std::vector<OffsetLocation> offsets;
		std::string error;

		for (const std::string name : { "GObjects", "GNames", "GWorld", "GEngine", "WorldSignificanceManagers", "ProcessEvent", "DrawTransition" })
		{
			const auto& text = *OffsetField(name);
			auto module = Rml::StringUtilities::StripWhitespace(*ModuleField(name));
			const bool ignored = config.IsOffsetIgnored(name);

			if (Rml::StringUtilities::StripWhitespace(text).empty())
			{
				if (ignored)
					offsets.push_back({ .name = name, .module = std::move(module), .ignored = true });
				else if (!module.empty())
				{
					errorText = name + " has a module but no offset.";
					return std::nullopt;
				}

				continue;
			}

			auto offset = ParseOffset(name, text, error);

			if (!offset)
			{
				errorText = error;
				return std::nullopt;
			}

			const auto* existing = config.FindOffset(name);
			const bool keepsSignature = existing && !existing->signature.empty() && text == OffsetText(existing);

			if (keepsSignature)
				*offset = *existing;

			offset->module = std::move(module);
			offset->ignored = ignored;
			offsets.push_back(std::move(*offset));
		}

		const auto processEventIndex = ParseIndex("ProcessEvent", processEventIndexText, error);
		const auto drawTransitionIndex = ParseIndex("DrawTransition", drawTransitionIndexText, error);

		if (!processEventIndex || !drawTransitionIndex)
		{
			errorText = error;
			return std::nullopt;
		}

		if (*version != config.version)
		{
			auto defaults = EngineConfig::Default(*version);
			defaults.memberOffsetOverrides = std::move(config.memberOffsetOverrides);
			config = std::move(defaults);
		}

		config.autoVersion = autoVersion;

		for (const auto& existing : config.offsets)
		{
			const bool isEdited = OffsetField(existing.name) != nullptr;

			if (!isEdited)
				offsets.push_back(existing);
		}

		config.offsets = std::move(offsets);
		config.processEventIndex = *processEventIndex;
		config.measuredMemberOffsets = autoVersion ? measuredMembers : std::map<std::string, int>();
		config.drawTransitionIndex = *drawTransitionIndex;
		config.decryptionScript = Rml::StringUtilities::StripWhitespace(decryptionScriptText);

		const bool casePreservingChanged = config.features.casePreservingName != casePreservingName;

		config.detectObjectArray = detectObjectArray;

		if (foundPointerXorKey)
			config.objectArray.pointerXorKey = *foundPointerXorKey;

		config.detectNamePool = detectNamePool;
		config.features.casePreservingName = casePreservingName;
		config.features.outlineNumber = outlineNumber;

		if (detectNamePool || casePreservingChanged)
			config.namePool = NamePoolLayout::Default(config.version, casePreservingName);

		if (autoVersion)
		{
			for (const auto& memberPath : foundMembers)
				config.memberOffsetOverrides.erase(memberPath);
		}

		return config;
	}

	bool Apply()
	{
		auto config = BuildConfig();
		if (!config)
			return false;

		Session::Config() = std::move(*config);

		return Session::SaveConfig();
	}

	void DirtyOffsetFields()
	{
		for (const char* name :
			{ "config_gobjects", "config_gobjects_module", "config_gnames", "config_gnames_module", "config_gworld", "config_gworld_module", "config_gengine", "config_gengine_module", "config_world_significance_managers",
				"config_world_significance_managers_module", "config_process_event", "config_process_event_module", "config_process_event_index", "config_draw_transition", "config_draw_transition_module", "config_draw_transition_index" })
			State::Dirty(name);
	}

	void DirtyFind()
	{
		State::Dirty("config_finding");
		State::Dirty("config_find_status");
		State::Dirty("config_find_failed");
	}

	void UpdateFindProgress()
	{
		if (!findJob.valid())
			return;

		const auto steps = findProgress.Steps();
		if (steps.empty())
			return;

		const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(DumpProgress::Clock::now() - steps.front().startTime).count();
		auto status = std::format("{}… ({} s)", steps.back().text, seconds);

		if (status == findStatus)
			return;

		findStatus = std::move(status);
		State::Dirty("config_find_status");
	}

	void StartFind()
	{
		if (findJob.valid() || !State::process)
			return;

		errorText.clear();
		State::Dirty("config_error");

		if (Session::IsBusy())
		{
			findFailed = true;
			findStatus = "Wait until the current dump or export finishes.";
			DirtyFind();
			return;
		}

		auto config = BuildConfig();
		if (!config)
			return;

		searchedConfig = *config;
		finding = true;
		findFailed = false;
		findStatus = "Searching the game for GNames, GObjects, GWorld, GEngine, WorldSignificanceManagers, ProcessEvent and DrawTransition…";
		DirtyFind();

		findProgress.Reset();

		findJob = std::async(std::launch::async, [config = std::move(*config), configDirectory = Session::ConfigDirectory(), process = &*State::process]() -> OffsetFinder::GlobalsSearch
		{
			const DumpProgress::Scope scope(findProgress);

			auto decryption = DecryptionScript::Load(config, configDirectory, [process]() { return process; });
			if (!decryption)
				return { {}, { "Decryption: " + decryption.error() } };

			return OffsetFinder::FindAll(*process, config, *decryption);
		});
	}

	void EditDecryption()
	{
		const auto script = Rml::StringUtilities::StripWhitespace(decryptionScriptText);
		if (script.empty())
			return;

		const auto path = DecryptionScript::ResolvePath(script, Session::ConfigDirectory()).lexically_normal();

		if (!std::filesystem::exists(path))
		{
			State::ShowToast("Couldn't find " + State::DisplayPath(path));
			return;
		}

		State::CloseDialog();
		ScriptWindow::OpenDecryption(path);
	}

	void ConfigAction(Rml::DataModelHandle model, Rml::Event&, const Rml::VariantList& arguments)
	{
		if (!arguments.empty() && arguments[0].Get<Rml::String>() == "find")
		{
			StartFind();
			return;
		}

		if (!arguments.empty() && arguments[0].Get<Rml::String>() == "edit-decryption")
		{
			EditDecryption();
			return;
		}

		if (arguments.empty() || arguments[0].Get<Rml::String>() != "save")
			return;

		errorText.clear();

		if (!Apply())
		{
			if (errorText.empty())
				errorText = "Couldn't write " + Session::ConfigPath().string();

			model.DirtyVariable("config_error");
			return;
		}

		State::CloseDialog();
		State::ShowToast("Saved " + Session::ConfigPath().filename().string());

		model.DirtyAllVariables();
	}
}

void EngineConfigDialog::Bind(Rml::DataModelConstructor& constructor)
{
	versionNames.emplace_back(autoVersionName);

	for (int index = static_cast<int>(EngineVersion::UE4_00); index <= static_cast<int>(EngineVersion::UE6_00); index++)
		versionNames.emplace_back(EngineVersionName(static_cast<EngineVersion>(index)));

	constructor.Bind("config_versions", &versionNames);
	constructor.Bind("config_version", &versionName);
	constructor.Bind("config_gobjects", &gObjectsText);
	constructor.Bind("config_gobjects_module", &gObjectsModuleText);
	constructor.Bind("config_gnames", &gNamesText);
	constructor.Bind("config_gnames_module", &gNamesModuleText);
	constructor.Bind("config_gworld", &gWorldText);
	constructor.Bind("config_gworld_module", &gWorldModuleText);
	constructor.Bind("config_gengine", &gEngineText);
	constructor.Bind("config_gengine_module", &gEngineModuleText);
	constructor.Bind("config_world_significance_managers", &worldSignificanceManagersText);
	constructor.Bind("config_world_significance_managers_module", &worldSignificanceManagersModuleText);
	constructor.Bind("config_process_event", &processEventText);
	constructor.Bind("config_process_event_module", &processEventModuleText);
	constructor.Bind("config_process_event_index", &processEventIndexText);
	constructor.Bind("config_draw_transition", &drawTransitionText);
	constructor.Bind("config_draw_transition_module", &drawTransitionModuleText);
	constructor.Bind("config_draw_transition_index", &drawTransitionIndexText);
	constructor.Bind("config_decryption_script", &decryptionScriptText);
	constructor.Bind("config_detect_objects", &detectObjectArray);
	constructor.Bind("config_detect_names", &detectNamePool);
	constructor.Bind("config_case_preserving", &casePreservingName);
	constructor.Bind("config_outline_number", &outlineNumber);
	constructor.Bind("config_error", &errorText);
	constructor.Bind("config_find_status", &findStatus);
	constructor.Bind("config_find_failed", &findFailed);

	if (auto handle = constructor.RegisterStruct<MemberRow>())
	{
		handle.RegisterMember("member", &MemberRow::member);
		handle.RegisterMember("game", &MemberRow::game);
	}

	constructor.RegisterArray<std::vector<MemberRow>>();

	constructor.Bind("config_member_rows", &memberRows);
	constructor.Bind("config_member_caption", &memberCaption);

	constructor.BindFunc("config_finding", [](Rml::Variant& value) { value = finding; });

	constructor.BindFunc("config_path", [](Rml::Variant& value) { value = State::DisplayPath(Session::ConfigPath()); });

	constructor.BindFunc("config_ready", [](Rml::Variant& value) { value = Session::IsConfigReady(); });

	constructor.BindFunc("config_file", [](Rml::Variant& value) { value = Session::ConfigPath().filename().string(); });

	constructor.BindFunc("config_gobjects_text", [](Rml::Variant& value)
	{
		const auto text = OffsetText(Session::Config().FindOffset("GObjects"));
		value = text.empty() ? OffsetPlaceholder("GObjects") : text;
	});

	constructor.BindFunc("config_gnames_text", [](Rml::Variant& value)
	{
		const auto text = OffsetText(Session::Config().FindOffset("GNames"));
		value = text.empty() ? OffsetPlaceholder("GNames") : text;
	});

	for (const std::string name : { "GObjects", "GNames", "GWorld", "GEngine", "WorldSignificanceManagers", "ProcessEvent", "DrawTransition" })
	{
		constructor.BindFunc(std::format("config_{}_placeholder", name), [name](Rml::Variant& value) { value = OffsetPlaceholder(name); });
	}

	constructor.BindEventCallback("engine_config", &ConfigAction);
}

void EngineConfigDialog::Open()
{
	const auto& config = Session::Config();

	versionName = config.autoVersion ? std::string(autoVersionName) : std::string(EngineVersionName(config.version));
	gObjectsText = OffsetText(config.FindOffset("GObjects"));
	gObjectsModuleText = ModuleText(config.FindOffset("GObjects"));
	gNamesText = OffsetText(config.FindOffset("GNames"));
	gNamesModuleText = ModuleText(config.FindOffset("GNames"));
	gWorldText = OffsetText(config.FindOffset("GWorld"));
	gWorldModuleText = ModuleText(config.FindOffset("GWorld"));
	gEngineText = OffsetText(config.FindOffset("GEngine"));
	gEngineModuleText = ModuleText(config.FindOffset("GEngine"));
	worldSignificanceManagersText = OffsetText(config.FindOffset("WorldSignificanceManagers"));
	worldSignificanceManagersModuleText = ModuleText(config.FindOffset("WorldSignificanceManagers"));
	processEventText = OffsetText(config.FindOffset("ProcessEvent"));
	processEventModuleText = ModuleText(config.FindOffset("ProcessEvent"));
	processEventIndexText = IndexText(config.processEventIndex);
	drawTransitionText = OffsetText(config.FindOffset("DrawTransition"));
	drawTransitionModuleText = ModuleText(config.FindOffset("DrawTransition"));
	drawTransitionIndexText = IndexText(config.drawTransitionIndex);

	measuredMembers = config.autoVersion ? config.measuredMemberOffsets : std::map<std::string, int>();
	foundPointerXorKey.reset();
	foundMembers.clear();
	memberRows.clear();

	if (!config.autoVersion)
		memberCaption = PresetCaption(config.version);
	else
		memberCaption = "Found in the game when dumping; Find offsets finds them now.";

	decryptionScriptText = config.decryptionScript;
	detectObjectArray = config.detectObjectArray;
	detectNamePool = config.detectNamePool;
	casePreservingName = config.features.casePreservingName;
	outlineNumber = config.features.outlineNumber;
	errorText.clear();

	if (!finding)
	{
		findStatus.clear();
		findFailed = false;
	}

	State::Model().DirtyAllVariables();
	State::OpenDialog("engine-config");
}

bool EngineConfigDialog::IsFinding()
{
	return findJob.valid();
}

void EngineConfigDialog::Update()
{
	if (!WindowHelpers::IsReady(findJob))
	{
		UpdateFindProgress();
		return;
	}

	const auto search = findJob.get();

	std::string foundText;

	for (const auto& found : search.found)
	{
		auto* offsetField = OffsetField(found.name);

		if (!offsetField)
			continue;

		*offsetField = std::format("0x{:X}", found.rva);
		*ModuleField(found.name) = found.module;

		if (found.pointerXorKey)
			foundPointerXorKey = found.pointerXorKey;

		auto* indexField = IndexField(found.name);

		if (indexField)
			*indexField = IndexText(found.vtableIndex);

		foundText += std::format("{}{} 0x{:X}", foundText.empty() ? "" : ", ", found.name, found.rva);

		if (!found.module.empty())
			foundText += std::format(" in {}", found.module);
	}

	std::string missingText;

	for (const auto& failure : search.failures)
		missingText += (missingText.empty() ? "" : " ") + failure + ".";

	findFailed = !search.failures.empty();
	findStatus = foundText.empty() ? "Nothing was found." : "Found " + foundText + ".";

	if (findFailed)
		findStatus += " " + missingText;

	const auto foundVersion = search.version.value_or(searchedConfig->version);

	if (searchedConfig->autoVersion && search.version)
		findStatus = std::format("Detected Unreal Engine {}. {}", EngineVersionName(foundVersion), findStatus);

	if (!searchedConfig->autoVersion)
	{
		memberRows.clear();
		memberCaption = PresetCaption(foundVersion);
	}
	else if (!search.memberOffsets.empty())
	{
		measuredMembers = search.changedMemberOffsets;

		foundMembers.clear();

		for (const auto& [memberPath, value] : search.memberOffsets)
			foundMembers.insert(memberPath);

		auto gameValues = search.memberOffsets;
		gameValues.insert(search.changedMemberOffsets.begin(), search.changedMemberOffsets.end());

		FillMemberRows(gameValues, MemberOrder(*searchedConfig));

		std::string notFoundText;

		for (const auto& memberPath : search.notFoundMembers)
			notFoundText += (notFoundText.empty() ? "" : ", ") + memberPath;

		memberCaption =
			notFoundText.empty() ? std::format("{} found in the game; Save keeps them.", search.memberOffsets.size()) : std::format("{} found in the game; Save keeps them. Not found: {}.", search.memberOffsets.size(), notFoundText);
	}
	else
	{
		memberCaption = "Not found; the log says why.";
	}

	finding = false;

	DirtyFind();
	DirtyOffsetFields();
	State::Dirty("config_member_rows");
	State::Dirty("config_member_caption");
}
