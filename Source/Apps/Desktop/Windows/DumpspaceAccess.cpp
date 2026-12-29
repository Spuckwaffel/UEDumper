#include "Apps/Desktop/Windows/DumpspaceAccess.hpp"

#include "Apps/Desktop/Settings.hpp"
#include "Apps/Desktop/State.hpp"
#include "Core/Base/Logger.hpp"

#include <utility>

namespace
{
	using DumpspaceAccess::Feature;

	constexpr const char* confirmDialog = "dumpspace-access";

	Feature askedFeature = Feature::Uploads;
	std::function<void()> confirmedAction;

	bool& SettingOf(const Feature feature)
	{
		return feature == Feature::Uploads ? Settings::dumpspaceUploads : Settings::dumpspaceDownloads;
	}

	void Change(const Feature feature, const bool isAllowed)
	{
		SettingOf(feature) = isAllowed;
		Settings::Save();

		Logger::Log(LogLevel::Info, "DUMPSPACE", "%s turned %s", feature == Feature::Uploads ? "Uploads" : "Config downloads", isAllowed ? "on" : "off");

		State::Dirty("dsa_uploads");
		State::Dirty("dsa_downloads");
	}

	void Ask(const Feature feature, std::function<void()> action)
	{
		askedFeature = feature;
		confirmedAction = std::move(action);

		State::Dirty("dsa_asks_uploads");
		State::OpenDialog(confirmDialog);
	}

	void Toggle(const Feature feature, const bool isAllowed)
	{
		if (isAllowed == SettingOf(feature))
			return;

		if (!isAllowed)
		{
			Change(feature, false);
			return;
		}

		Ask(feature, [] { State::OpenDialog("settings"); });
	}

	void AccessAction(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
	{
		if (arguments.empty() || State::dialog != confirmDialog || arguments[0].Get<Rml::String>() != "confirm")
			return;

		Change(askedFeature, true);
		State::CloseDialog();

		if (const auto action = std::exchange(confirmedAction, nullptr))
			action();
	}
}

void DumpspaceAccess::Bind(Rml::DataModelConstructor& constructor)
{
	constructor.BindFunc("dsa_uploads", [](Rml::Variant& value) { value = Settings::dumpspaceUploads; }, [](const Rml::Variant& value) { Toggle(Feature::Uploads, value.Get<bool>()); });

	constructor.BindFunc("dsa_downloads", [](Rml::Variant& value) { value = Settings::dumpspaceDownloads; }, [](const Rml::Variant& value) { Toggle(Feature::ConfigDownloads, value.Get<bool>()); });

	constructor.BindFunc("dsa_asks_uploads", [](Rml::Variant& value) { value = askedFeature == Feature::Uploads; });

	constructor.BindEventCallback("dumpspace_access", &AccessAction);
}

void DumpspaceAccess::Require(const Feature feature, std::function<void()> whenAllowed)
{
	if (SettingOf(feature))
	{
		whenAllowed();
		return;
	}

	Ask(feature, std::move(whenAllowed));
}
