#include "Apps/Desktop/Windows/Palette.hpp"

#include "Apps/Desktop/Workspace.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/Windows/EditorWindow.hpp"

#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/StringUtilities.h>

#include <algorithm>

namespace
{
	struct PaletteResult
	{
		Rml::String id;
		Rml::String kind;
		Rml::String before;
		Rml::String match;
		Rml::String after;
		Rml::String where;
		bool selected = false;
	};

	constexpr size_t maximumResults = 60;

	Rml::String query;
	int selectedIndex = 0;
	std::vector<PaletteResult> results;

	void RefreshResults()
	{
		struct Candidate
		{
			const std::string* name = nullptr;
			const char* kind = nullptr;
			size_t position = 0;
			size_t score = 0;
		};

		results.clear();

		const auto lowerQuery = Rml::StringUtilities::ToLower(Rml::StringUtilities::StripWhitespace(query));
		if (lowerQuery.empty())
			return;

		std::vector<Candidate> candidates;

		const auto consider = [&candidates, &lowerQuery](const std::string& name, const char* kind)
		{
			const auto lowerName = Rml::StringUtilities::ToLower(name);
			const auto position = lowerName.find(lowerQuery);

			if (position == std::string::npos)
				return;

			const size_t rank = lowerName == lowerQuery ? 0 : position == 0 ? 1 : 2;

			candidates.push_back({ &name, kind, position, rank * 1000 + name.size() });
		};

		for (const auto& packageEntry : Workspace::Packages())
		{
			for (const auto& structEntry : packageEntry.classes)
				consider(structEntry.name, "class");

			for (const auto& structEntry : packageEntry.structs)
				consider(structEntry.name, "struct");

			for (const auto& enumEntry : packageEntry.enums)
				consider(enumEntry.name, "enum");

			for (const auto& functionEntry : packageEntry.functions)
				consider(functionEntry.key, "function");
		}

		std::ranges::stable_sort(candidates, {}, &Candidate::score);

		const size_t matchLength = lowerQuery.size();

		for (size_t index = 0; index < candidates.size() && index < maximumResults; index++)
		{
			const auto& candidate = candidates[index];
			const auto& name = *candidate.name;

			results.push_back({
				.id = name,
				.kind = candidate.kind,
				.before = name.substr(0, candidate.position),
				.match = name.substr(candidate.position, matchLength),
				.after = name.substr(candidate.position + matchLength),
				.where = Workspace::PackageOf(name)->name,
				.selected = static_cast<int>(index) == selectedIndex,
			});
		}
	}

	void OpenResult(const std::string& id)
	{
		State::CloseDialog();

		EditorWindow::OpenObject(id);
	}

	void PaletteOpen(Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments)
	{
		if (!arguments.empty())
			OpenResult(arguments[0].Get<Rml::String>());
	}
}

void Palette::Bind(Rml::DataModelConstructor& constructor)
{
	if (auto handle = constructor.RegisterStruct<PaletteResult>())
	{
		handle.RegisterMember("id", &PaletteResult::id);
		handle.RegisterMember("kind", &PaletteResult::kind);
		handle.RegisterMember("before", &PaletteResult::before);
		handle.RegisterMember("match", &PaletteResult::match);
		handle.RegisterMember("after", &PaletteResult::after);
		handle.RegisterMember("where", &PaletteResult::where);
		handle.RegisterMember("selected", &PaletteResult::selected);
	}

	constructor.RegisterArray<std::vector<PaletteResult>>();

	constructor.Bind("palette_query", &query);
	constructor.Bind("palette_results", &results);

	constructor.BindFunc("palette_hint", [](Rml::Variant& value)
	{
		if (!Rml::StringUtilities::StripWhitespace(query).empty())
			value = Rml::String("No objects match.");
		else
			value = "Type to search " + Workspace::FormatCount(static_cast<int64_t>(Workspace::ObjectCount())) + " classes, structs, enums and functions.";
	});

	constructor.BindEventCallback("palette_open", &PaletteOpen);
}

void Palette::Update(Rml::DataModelHandle model)
{
	if (!model.IsVariableDirty("palette_query"))
		return;

	selectedIndex = 0;
	RefreshResults();

	model.DirtyVariable("palette_results");
	model.DirtyVariable("palette_hint");
}

void Palette::Open()
{
	if (!State::HasPackages())
		return;

	query.clear();
	selectedIndex = 0;
	results.clear();

	State::OpenDialog("palette");
	State::Dirty("palette_query");
	State::Dirty("palette_results");
}

bool Palette::HandleKey(const Rml::Input::KeyIdentifier key)
{
	if (State::dialog != "palette" || results.empty())
		return false;

	if (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER)
	{
		OpenResult(results[static_cast<size_t>(selectedIndex)].id);
		return true;
	}

	int direction = 0;

	if (key == Rml::Input::KI_DOWN)
		direction = 1;
	else if (key == Rml::Input::KI_UP)
		direction = -1;
	else
		return false;

	const int resultCount = static_cast<int>(results.size());

	selectedIndex = (selectedIndex + direction + resultCount) % resultCount;

	for (size_t index = 0; index < results.size(); index++)
		results[index].selected = static_cast<int>(index) == selectedIndex;

	State::Dirty("palette_results");
	return true;
}
