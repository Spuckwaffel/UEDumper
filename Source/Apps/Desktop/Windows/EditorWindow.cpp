#include "Apps/Desktop/Windows/EditorWindow.hpp"

#include "Apps/Desktop/Windows/WindowHelpers.hpp"
#include "Core/Base/Logger.hpp"
#include "Apps/Desktop/Automation.hpp"
#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/Settings.hpp"
#include "Apps/Desktop/Workspace.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/Export/SdkGenerator.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/VirtualList.hpp"
#include "Apps/Desktop/Interface.hpp"

#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/StringUtilities.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>

namespace
{
	using Workspace::TypeToken;

	struct HistoryEntry
	{
		std::string kind;
		std::string item;
	};

	struct Tab
	{
		std::string packageName;
		std::string kind;
		std::string item;
		std::vector<HistoryEntry> history;
		int historyIndex = -1;
		std::string find;
	};

	struct PackageRow
	{
		Rml::String name;
		int count = 0;
		bool selected = false;
	};

	struct TabView
	{
		Rml::String name;
		bool selected = false;
	};

	struct DetailView
	{
		Rml::String label;
		Rml::String value;
		Rml::String note;
		Rml::String copyValue;
		Rml::String copyToast;
	};

	struct SegmentView
	{
		Rml::String left;
		Rml::String width;
		Rml::String kind;
	};

	struct MemberView
	{
		int index = 0;
		Rml::String offset;
		Rml::String name;
		Rml::String kind;
		Rml::String size;
		std::vector<TypeToken> tokens;
		bool missed = false;
		bool edited = false;
		bool unknownBit = false;
		bool match = false;
	};

	struct EnumItemView
	{
		Rml::String name;
		Rml::String value;
		bool faint = false;
	};

	struct ParamView
	{
		Rml::String name;
		Rml::String kind;
		std::vector<TypeToken> tokens;
		bool out = false;
	};

	struct PrototypeLine
	{
		std::vector<TypeToken> tokens;
	};

	struct EntryView
	{
		Rml::String kind;
		bool standalone = false;
		Rml::String title;
		Rml::String openName;
		Rml::String copyName;
		Rml::String structName;
		int editedCount = 0;
		int missedCount = 0;
		std::vector<Rml::String> chain;
		Rml::String fullName;
		Rml::String underlyingType;
		std::vector<Rml::String> flags;
		std::vector<DetailView> details;
		bool hasLayout = false;
		Rml::String inheritedWidth = "0%";
		Rml::String inheritedLabel;
		Rml::String sizeLabel;
		std::vector<SegmentView> segments;
		std::vector<MemberView> members;
		Rml::String emptyText;
		Rml::String moreText;
		std::vector<EnumItemView> items;
		std::vector<PrototypeLine> prototype;
		std::vector<ParamView> params;
	};

	struct KindTabView
	{
		Rml::String key;
		Rml::String label;
		int count = 0;
		bool selected = false;
	};

	struct ContentsRow
	{
		Rml::String type;
		Rml::String id;
		Rml::String label;
		bool function = false;
		bool empty = false;
		bool selected = false;
	};

	struct OverrideSubtype
	{
		bool has = false;
		bool clickable = false;
		Rml::String propertyType;
		Rml::String propertyName;
	};

	struct OverrideRow
	{
		bool clickable = false;
		Rml::String propertyType;
		Rml::String propertyName;
		OverrideSubtype firstSubtype;
		OverrideSubtype secondSubtype;
		Rml::String name;
		Rml::String bit = "0";
		Rml::String offset;
		Rml::String size;
	};

	constexpr std::array kindKeys{ "structs", "classes", "functions", "enums" };

	std::vector<Tab> tabs;
	int activeTabIndex = -1;
	std::string contentsKind = "classes";

	Rml::String packageFilter;
	std::vector<PackageRow> packageRows;
	Rml::String packageCountText;

	std::vector<TabView> tabViews;
	bool canGoBack = false;
	bool canGoForward = false;
	Rml::String crumbPackage;
	Rml::String crumbKind;
	Rml::String crumbCurrent;
	bool crumbHasObject = false;
	Rml::String findText;
	bool findEnabled = false;
	Rml::String findCount;

	constexpr size_t initialEntryCount = 12;
	constexpr float minimumOverscan = 400.0f;

	std::vector<EntryView> allEntries;
	std::vector<EntryView> entries;
	std::vector<float> entryHeights;
	std::string entriesKey;
	size_t firstEntry = 0;
	size_t lastEntry = 0;
	bool entriesChanged = false;
	bool entriesScrollReset = false;
	Rml::String entriesTop = "0px";
	Rml::String entriesBottom = "0px";
	Rml::String viewerEmptyTitle;
	Rml::String viewerEmptyText;

	Rml::String contentsTitle;
	std::vector<KindTabView> kindTabs;
	Rml::String contentsFilter;
	std::vector<ContentsRow> contentsRows;
	std::vector<ContentsRow> visibleContentsRows;
	VirtualList contentsList("contents-list", 26.0f);
	int contentsRevision = 0;
	int shownContentsRevision = -1;

	bool packageMenuVisible = false;
	Rml::String packageMenuName;
	Rml::String packageMenuSummary;
	Rml::String packageMenuLeft = "0px";
	Rml::String packageMenuTop = "0px";

	Rml::String editStructName;
	int editMemberIndex = -1;
	Rml::String editTitle;
	Rml::String bitName;
	Rml::String bitPlaceholder;
	bool bitIsBool = true;
	Rml::String editError;
	std::vector<OverrideRow> overrideRows;
	bool useSubtypes = false;
	bool useTwoSubtypes = false;

	Rml::String KindLabel(const std::string& kind)
	{
		if (kind == "classes")
			return "Classes";

		if (kind == "structs")
			return "Structs";

		if (kind == "functions")
			return "Functions";

		return "Enums";
	}

	Tab* ActiveTab()
	{
		if (activeTabIndex < 0 || activeTabIndex >= static_cast<int>(tabs.size()))
			return nullptr;

		return &tabs[static_cast<size_t>(activeTabIndex)];
	}

	size_t KindCount(const Workspace::Package& packageEntry, const std::string& kind)
	{
		if (kind == "classes")
			return packageEntry.classes.size();

		if (kind == "structs")
			return packageEntry.structs.size();

		if (kind == "functions")
			return packageEntry.functions.size();

		return packageEntry.enums.size();
	}

	std::string FirstItemOf(const Workspace::Package& packageEntry, const std::string& kind)
	{
		if (kind == "classes")
			return packageEntry.classes.front().name;

		if (kind == "structs")
			return packageEntry.structs.front().name;

		if (kind == "functions")
			return packageEntry.functions.front().key;

		return packageEntry.enums.front().name;
	}

	std::string KindOfObject(const std::string& name)
	{
		if (const auto* structEntry = Workspace::FindStruct(name))
			return structEntry->isClass ? "classes" : "structs";

		if (Workspace::FindEnum(name))
			return "enums";

		return "functions";
	}

	void NavigateTab(Tab& tab, const std::string& kind, const std::string& item)
	{
		tab.kind = kind;
		tab.item = item;

		if (tab.historyIndex >= 0)
		{
			const auto& current = tab.history[static_cast<size_t>(tab.historyIndex)];

			if (current.kind == kind && current.item == item)
				return;
		}

		tab.history.resize(static_cast<size_t>(tab.historyIndex + 1));
		tab.history.push_back({ kind, item });
		tab.historyIndex = static_cast<int>(tab.history.size()) - 1;
	}

	bool MemberMatches(const Workspace::Member& member, const std::string& query)
	{
		if (query.empty())
			return false;

		const auto lowerQuery = TextHelpers::Lowercase(query);

		return TextHelpers::Lowercase(member.name).find(lowerQuery) != std::string::npos || TextHelpers::Lowercase(member.type).find(lowerQuery) != std::string::npos;
	}

	DetailView Detail(const Rml::String& label, const Rml::String& value, const Rml::String& copyValue = {}, const Rml::String& copyToast = {})
	{
		return { .label = label, .value = value, .note = {}, .copyValue = copyValue, .copyToast = copyToast };
	}

	constexpr size_t listRowLimit = 50;

	EntryView StructEntryView(const Workspace::Struct& structEntry, const Tab& tab, const bool standalone)
	{
		const auto chain = Workspace::SuperChain(structEntry);
		const auto inherited = Workspace::InheritedSize(structEntry);

		EntryView view{
			.kind = structEntry.isClass ? "class" : "struct",
			.standalone = standalone,
			.title = structEntry.name,
			.openName = structEntry.name,
			.copyName = structEntry.name,
			.structName = structEntry.name,
			.fullName = structEntry.fullName,
		};

		for (size_t index = 0; index + 1 < chain.size(); index++)
			view.chain.push_back(chain[index]->name);

		auto sizeDetail = Detail("Size", Workspace::ShortHex(structEntry.size));
		sizeDetail.note = "(" + Workspace::FormatCount(structEntry.size) + ")";

		view.details.push_back(sizeDetail);
		view.details.push_back(Detail("Own range", Workspace::ShortHex(inherited) + " – " + Workspace::ShortHex(structEntry.size)));
		view.details.push_back(Detail("Address", Workspace::ShortHex(structEntry.address), Workspace::ShortHex(structEntry.address), "Copied address"));
		view.details.push_back(Detail(structEntry.isClass ? "Class index" : "Struct index", "#" + std::to_string(structEntry.index)));

		if (structEntry.size > 0)
		{
			const double size = structEntry.size;

			view.hasLayout = true;
			view.inheritedWidth = std::format("{:.3f}%", inherited / size * 100.0);
			view.inheritedLabel = inherited ? "inherited to " + Workspace::ShortHex(inherited) : "";
			view.sizeLabel = Workspace::ShortHex(structEntry.size);

			for (const auto& member : structEntry.members)
			{
				view.segments.push_back({
					.left = std::format("{:.3f}%", member.offset / size * 100.0),
					.width = std::format("{:.3f}%", std::max(member.size / size * 100.0, 0.15)),
					.kind = Workspace::MemberKind(member),
				});
			}
		}

		const size_t shownMembers = standalone || !tab.find.empty() ? structEntry.members.size() : std::min(structEntry.members.size(), listRowLimit);

		for (size_t index = 0; index < structEntry.members.size(); index++)
		{
			const auto& member = structEntry.members[index];
			const bool isBit = member.bit >= 0;

			view.editedCount += member.edited ? 1 : 0;
			view.missedCount += member.missed ? 1 : 0;

			if (index >= shownMembers)
				continue;

			view.members.push_back({
				.index = static_cast<int>(index),
				.offset = isBit ? Workspace::Hex(member.offset) + ":" + std::to_string(member.bit) : Workspace::Hex(member.offset),
				.name = isBit ? member.name + " : 1" : member.name,
				.kind = Workspace::MemberKind(member),
				.size = Workspace::ShortHex(member.size),
				.tokens = member.missed ? std::vector<TypeToken>{ { "unsigned char", "faint" } } : Workspace::TypeTokens(member.type),
				.missed = member.missed,
				.edited = member.edited,
				.unknownBit = member.missed && isBit,
				.match = MemberMatches(member, tab.find),
			});
		}

		if (shownMembers < structEntry.members.size())
			view.moreText = std::format("Show all {} members", structEntry.members.size());

		if (structEntry.members.empty())
		{
			view.emptyText = "No members of its own";

			if (inherited)
				view.emptyText += ". Everything up to " + Workspace::ShortHex(inherited) + " comes from " + structEntry.superName;

			view.emptyText += ".";
		}

		return view;
	}

	EntryView EnumEntryView(const Workspace::Enum& enumEntry, const bool standalone)
	{
		EntryView view{
			.kind = "enum",
			.standalone = standalone,
			.title = enumEntry.name,
			.openName = enumEntry.name,
			.copyName = enumEntry.name,
			.fullName = enumEntry.fullName,
			.underlyingType = enumEntry.type,
		};

		view.details.push_back(Detail("Items", std::to_string(enumEntry.items.size())));
		view.details.push_back(Detail("Address", Workspace::ShortHex(enumEntry.address), Workspace::ShortHex(enumEntry.address), "Copied address"));
		view.details.push_back(Detail("Enum index", "#" + std::to_string(enumEntry.index)));

		const size_t shownItems = standalone ? enumEntry.items.size() : std::min(enumEntry.items.size(), listRowLimit);

		for (size_t index = 0; index < shownItems; index++)
		{
			const auto& item = enumEntry.items[index];
			const bool isLast = index + 1 == enumEntry.items.size();

			view.items.push_back({ item.name, std::to_string(item.value), isLast && item.name.ends_with("_MAX") });
		}

		if (shownItems < enumEntry.items.size())
			view.moreText = std::format("Show all {} items", enumEntry.items.size());

		return view;
	}

	void AppendTokens(std::vector<TypeToken>& tokens, std::vector<TypeToken> appended)
	{
		tokens.insert(tokens.end(), std::make_move_iterator(appended.begin()), std::make_move_iterator(appended.end()));
	}

	std::vector<TypeToken> ParameterTokens(const Workspace::Parameter& parameter)
	{
		auto tokens = Workspace::TypeTokens(parameter.type);

		if (parameter.out)
			tokens.push_back({ "&", "faint" });

		tokens.push_back({ " ", "plain" });
		tokens.push_back({ parameter.name, "muted" });

		return tokens;
	}

	std::vector<PrototypeLine> PrototypeLines(const Workspace::Function& functionEntry)
	{
		std::vector<TypeToken> head = Workspace::TypeTokens(functionEntry.returnType);

		head.push_back({ " ", "plain" });
		head.push_back({ functionEntry.owner, Workspace::HasObject(functionEntry.owner) ? "link" : "plain" });
		head.push_back({ "::", "faint" });
		head.push_back({ functionEntry.name, "fn" });
		head.push_back({ "(", "faint" });

		if (functionEntry.params.size() <= 1)
		{
			if (!functionEntry.params.empty())
				AppendTokens(head, ParameterTokens(functionEntry.params.front()));

			head.push_back({ ");", "faint" });
			return { { std::move(head) } };
		}

		std::vector<PrototypeLine> lines{ { std::move(head) } };

		for (size_t index = 0; index < functionEntry.params.size(); index++)
		{
			std::vector<TypeToken> line{ { "    ", "plain" } };

			AppendTokens(line, ParameterTokens(functionEntry.params[index]));

			if (index + 1 < functionEntry.params.size())
				line.push_back({ ",", "faint" });

			lines.push_back({ std::move(line) });
		}

		lines.push_back({ { { ");", "faint" } } });
		return lines;
	}

	EntryView FunctionEntryView(const Workspace::Function& functionEntry, const bool standalone)
	{
		EntryView view{
			.kind = "function",
			.standalone = standalone,
			.title = functionEntry.owner + "::" + functionEntry.name,
			.openName = functionEntry.key,
			.copyName = functionEntry.name,
			.fullName = functionEntry.fullName,
			.flags = functionEntry.flags,
			.prototype = PrototypeLines(functionEntry),
		};

		const auto offsetText = Workspace::Hex(functionEntry.binaryOffset, 6);

		view.details.push_back(Detail("Offset in binary", offsetText, offsetText, "Copied offset"));

		if (functionEntry.customExecOffset != 0)
		{
			const auto customExecText = Workspace::Hex(functionEntry.customExecOffset, 6);

			view.details.push_back(Detail(functionEntry.customExecClass, customExecText, customExecText, "Copied offset"));
		}

		view.details.push_back(Detail("Address", Workspace::ShortHex(functionEntry.address), Workspace::ShortHex(functionEntry.address), "Copied address"));
		view.details.push_back(Detail("Function index", "#" + std::to_string(functionEntry.index)));

		for (const auto& parameter : functionEntry.params)
		{
			const Workspace::Member asMember{ .type = parameter.type };

			view.params.push_back({ parameter.name, Workspace::MemberKind(asMember), Workspace::TypeTokens(parameter.type), parameter.out });
		}

		return view;
	}

	void RefreshPackages()
	{
		const auto query = TextHelpers::Lowercase(Rml::StringUtilities::StripWhitespace(packageFilter));
		const auto* tab = ActiveTab();
		const auto& packages = Workspace::Packages();

		packageRows.clear();

		for (const auto& packageEntry : packages)
		{
			if (!query.empty() && TextHelpers::Lowercase(packageEntry.name).find(query) == std::string::npos)
				continue;

			packageRows.push_back({ packageEntry.name, static_cast<int>(packageEntry.ItemCount()), tab && tab->packageName == packageEntry.name });
		}

		packageCountText = packageRows.size() == packages.size() ? Workspace::FormatCount(packages.size()) : Workspace::FormatCount(packageRows.size()) + " of " + Workspace::FormatCount(packages.size());
	}

	void RefreshTabs()
	{
		tabViews.clear();

		for (size_t index = 0; index < tabs.size(); index++)
			tabViews.push_back({ tabs[index].packageName, static_cast<int>(index) == activeTabIndex });
	}

	float EstimateEntryHeight(const EntryView& entry)
	{
		constexpr float headerHeight = 220.0f;
		constexpr float rowHeight = 28.0f;

		const size_t rowCount = entry.members.size() + entry.items.size() + entry.params.size() + entry.prototype.size() + (entry.moreText.empty() ? 0 : 1);

		return (headerHeight + rowHeight * static_cast<float>(rowCount)) * Interface::GetContext()->GetDensityIndependentPixelRatio();
	}

	void ShowEntries(const size_t first, const size_t last)
	{
		firstEntry = first;
		lastEntry = last;

		entries.assign(allEntries.begin() + static_cast<std::ptrdiff_t>(first), allEntries.begin() + static_cast<std::ptrdiff_t>(last));

		float heightAbove = 0.0f;
		float heightBelow = 0.0f;

		for (size_t index = 0; index < entryHeights.size(); index++)
		{
			if (index < first)
				heightAbove += entryHeights[index];
			else if (index >= last)
				heightBelow += entryHeights[index];
		}

		entriesTop = std::format("{}px", heightAbove);
		entriesBottom = std::format("{}px", heightBelow);
		entriesChanged = true;

		State::Dirty("entries");
		State::Dirty("entries_top");
		State::Dirty("entries_bottom");
	}

	void UpdateEntryWindow()
	{
		auto* document = Interface::GetDocument();
		auto* viewer = document ? document->GetElementById("entry-viewer") : nullptr;

		if (!viewer || allEntries.empty())
			return;

		if (entriesScrollReset)
		{
			viewer->SetScrollTop(0.0f);
			entriesScrollReset = false;
		}

		const float scrollTop = viewer->GetScrollTop();
		float scrollAdjust = 0.0f;

		if (!entriesChanged)
		{
			float position = 0.0f;

			for (size_t index = 0; index < firstEntry; index++)
				position += entryHeights[index];

			size_t index = firstEntry;

			for (int childIndex = 0; childIndex < viewer->GetNumChildren() && index < lastEntry; childIndex++)
			{
				auto* child = viewer->GetChild(childIndex);

				if (!child->IsClassSet("entry") || child->GetComputedValues().display() == Rml::Style::Display::None)
					continue;

				const float height = child->GetBox().GetSize(Rml::BoxArea::Border).y;

				if (height > 0.0f && std::abs(height - entryHeights[index]) > 0.5f)
				{
					if (position + entryHeights[index] <= scrollTop)
						scrollAdjust += height - entryHeights[index];

					entryHeights[index] = height;
				}

				position += entryHeights[index];
				index++;
			}
		}

		entriesChanged = false;

		if (scrollAdjust != 0.0f)
			viewer->SetScrollTop(scrollTop + scrollAdjust);

		const float viewTop = scrollTop + scrollAdjust;
		const float viewHeight = viewer->GetClientHeight();
		const float overscan = std::max(viewHeight, minimumOverscan * Interface::GetContext()->GetDensityIndependentPixelRatio());

		size_t first = allEntries.size() - 1;
		size_t last = allEntries.size();
		float position = 0.0f;

		for (size_t index = 0; index < allEntries.size(); index++)
		{
			if (position + entryHeights[index] > viewTop - overscan)
			{
				first = index;
				break;
			}

			position += entryHeights[index];
		}

		for (size_t index = first; index < allEntries.size(); index++)
		{
			if (position >= viewTop + viewHeight + overscan)
			{
				last = index;
				break;
			}

			position += entryHeights[index];
		}

		last = std::max(last, first + 1);

		if (first != firstEntry || last != lastEntry)
			ShowEntries(first, last);
	}

	void RefreshViewer()
	{
		allEntries.clear();
		entries.clear();
		entriesChanged = true;
		viewerEmptyTitle.clear();
		viewerEmptyText.clear();

		const auto* tab = ActiveTab();
		if (!tab)
			return;

		const auto* packageEntry = Workspace::FindPackage(tab->packageName);
		if (!packageEntry)
			return;

		canGoBack = tab->historyIndex > 0;
		canGoForward = tab->historyIndex < static_cast<int>(tab->history.size()) - 1;
		crumbPackage = tab->packageName;
		crumbKind = KindLabel(tab->kind);
		crumbHasObject = !tab->item.empty();
		crumbCurrent = tab->item.empty() ? "All " + TextHelpers::Lowercase(crumbKind) : tab->item;
		findEnabled = tab->kind == "classes" || tab->kind == "structs";
		findText = tab->find;

		const bool standalone = !tab->item.empty();

		if (tab->kind == "classes" || tab->kind == "structs")
		{
			const auto& structs = tab->kind == "classes" ? packageEntry->classes : packageEntry->structs;

			for (const auto& structEntry : structs)
			{
				if (!standalone || structEntry.name == tab->item)
					allEntries.push_back(StructEntryView(structEntry, *tab, standalone));
			}
		}
		else if (tab->kind == "enums")
		{
			for (const auto& enumEntry : packageEntry->enums)
			{
				if (!standalone || enumEntry.name == tab->item)
					allEntries.push_back(EnumEntryView(enumEntry, standalone));
			}
		}
		else
		{
			for (const auto& functionEntry : packageEntry->functions)
			{
				if (!standalone || functionEntry.key == tab->item)
					allEntries.push_back(FunctionEntryView(functionEntry, standalone));
			}
		}

		int matchCount = 0;

		for (const auto& entry : allEntries)
			matchCount += static_cast<int>(std::ranges::count_if(entry.members, [](const MemberView& member) { return member.match; }));

		findCount = tab->find.empty() ? "" : matchCount ? std::to_string(matchCount) + " found" : "None";

		if (allEntries.empty())
		{
			viewerEmptyTitle = "No " + TextHelpers::Lowercase(KindLabel(tab->kind));
			viewerEmptyText = tab->packageName + " has no " + TextHelpers::Lowercase(KindLabel(tab->kind)) + ".";
		}

		const std::string key = tab->packageName + '\n' + tab->kind + '\n' + tab->item;

		if (key != entriesKey || entryHeights.size() != allEntries.size())
		{
			entriesKey = key;
			entryHeights.clear();

			for (const auto& entry : allEntries)
				entryHeights.push_back(EstimateEntryHeight(entry));

			firstEntry = 0;
			lastEntry = 0;
			entriesScrollReset = true;
		}

		const size_t first = std::min(firstEntry, allEntries.size());
		const size_t last = lastEntry > first ? std::min(lastEntry, allEntries.size()) : std::min(allEntries.size(), first + initialEntryCount);

		ShowEntries(first, last);
	}

	void RefreshContents()
	{
		kindTabs.clear();
		contentsRows.clear();
		contentsRevision++;

		const auto* tab = ActiveTab();
		if (!tab)
			return;

		const auto* packageEntry = Workspace::FindPackage(tab->packageName);
		if (!packageEntry)
			return;

		contentsTitle = packageEntry->name;

		for (const auto* kind : kindKeys)
			kindTabs.push_back({ kind, KindLabel(kind), static_cast<int>(KindCount(*packageEntry, kind)), contentsKind == kind });

		const auto query = TextHelpers::Lowercase(Rml::StringUtilities::StripWhitespace(contentsFilter));
		const bool sameKind = tab->kind == contentsKind;

		contentsRows.push_back({
			.type = "show-all",
			.id = {},
			.label = "All " + TextHelpers::Lowercase(KindLabel(contentsKind)),
			.function = false,
			.empty = false,
			.selected = sameKind && tab->item.empty(),
		});

		const auto matches = [&query](const std::string& text) { return query.empty() || TextHelpers::Lowercase(text).find(query) != std::string::npos; };

		if (contentsKind == "functions")
		{
			std::string lastOwner;

			for (const auto& functionEntry : packageEntry->functions)
			{
				if (!matches(functionEntry.name) && !matches(functionEntry.owner))
					continue;

				if (functionEntry.owner != lastOwner)
				{
					contentsRows.push_back({ .type = "group", .label = functionEntry.owner });
					lastOwner = functionEntry.owner;
				}

				contentsRows.push_back({
					.type = "item",
					.id = functionEntry.key,
					.label = functionEntry.name,
					.function = true,
					.selected = sameKind && tab->item == functionEntry.key,
				});
			}

			return;
		}

		if (contentsKind == "enums")
		{
			for (const auto& enumEntry : packageEntry->enums)
			{
				if (matches(enumEntry.name))
					contentsRows.push_back({ .type = "item", .id = enumEntry.name, .label = enumEntry.name, .selected = sameKind && tab->item == enumEntry.name });
			}

			return;
		}

		const auto& structs = contentsKind == "classes" ? packageEntry->classes : packageEntry->structs;

		for (const auto& structEntry : structs)
		{
			if (!matches(structEntry.name))
				continue;

			contentsRows.push_back({
				.type = "item",
				.id = structEntry.name,
				.label = structEntry.name,
				.empty = structEntry.members.empty(),
				.selected = sameKind && tab->item == structEntry.name,
			});
		}
	}

	void RefreshAll()
	{
		RefreshPackages();
		RefreshTabs();
		RefreshViewer();
		RefreshContents();

		State::Model().DirtyAllVariables();
	}

	void OpenPackage(const std::string& packageName, const std::string& kind = {}, const std::string& item = {})
	{
		const auto* packageEntry = Workspace::FindPackage(packageName);
		if (!packageEntry)
			return;

		if (packageEntry->ItemCount() == 0)
		{
			Logger::Log(LogLevel::Warning, "PACKAGE", "failed to open package: package is empty!");
			return;
		}

		auto tabIterator = std::ranges::find(tabs, packageName, &Tab::packageName);

		if (tabIterator == tabs.end())
		{
			const auto firstKind = *std::ranges::find_if(kindKeys, [packageEntry](const char* kindKey) { return KindCount(*packageEntry, kindKey) > 0; });

			Tab tab{ .packageName = packageName };
			NavigateTab(tab, firstKind, FirstItemOf(*packageEntry, firstKind));

			tabs.push_back(std::move(tab));
			tabIterator = std::prev(tabs.end());
		}

		if (!kind.empty())
			NavigateTab(*tabIterator, kind, item);

		activeTabIndex = static_cast<int>(std::distance(tabs.begin(), tabIterator));
		contentsKind = tabIterator->kind;
		contentsFilter.clear();

		RefreshAll();
	}

	OverrideRow NewOverrideRow(const Workspace::Member& member)
	{
		return { .offset = std::format("{:X}", member.offset) };
	}

	void OpenEditDialog(const std::string& structName, const int memberIndex, const bool bitDialog)
	{
		const auto* structEntry = Workspace::FindStruct(structName);
		if (!structEntry || memberIndex < 0 || memberIndex >= static_cast<int>(structEntry->members.size()))
			return;

		const auto& member = structEntry->members[static_cast<size_t>(memberIndex)];

		editStructName = structName;
		editMemberIndex = memberIndex;
		editError.clear();

		if (bitDialog)
		{
			editTitle = Workspace::Hex(member.offset) + ":" + std::to_string(member.bit);
			bitName.clear();
			bitPlaceholder = member.name;
			bitIsBool = true;

			State::OpenDialog("edit-bit");
		}
		else
		{
			editTitle = structName + " · " + member.name + " at " + Workspace::Hex(member.offset) + ", " + Workspace::ShortHex(member.size) + " bytes";
			overrideRows = { NewOverrideRow(member) };
			useSubtypes = false;
			useTwoSubtypes = false;

			State::OpenDialog("edit-member");
		}

		State::Model().DirtyAllVariables();
	}

	bool IsValidIdentifier(const std::string& name)
	{
		if (name.empty() || std::isdigit(static_cast<unsigned char>(name.front())))
			return false;

		return std::ranges::all_of(name, [](const char character) { return std::isalnum(static_cast<unsigned char>(character)) || character == '_'; });
	}

	std::optional<uint32_t> ParseHex(const std::string& text)
	{
		const auto trimmed = Rml::StringUtilities::StripWhitespace(text);

		if (trimmed.empty() || !std::ranges::all_of(trimmed, [](const char character) { return std::isxdigit(static_cast<unsigned char>(character)); }))
			return std::nullopt;

		return static_cast<uint32_t>(std::stoul(trimmed, nullptr, 16));
	}

	Reflection::Struct* DatabaseStruct(const std::string& name)
	{
		const auto* structEntry = Workspace::FindStruct(name);
		if (!structEntry || editMemberIndex < 0 || editMemberIndex >= static_cast<int>(structEntry->members.size()))
			return nullptr;

		auto* structure = Session::Database().FindStruct(structEntry->fullName);
		if (!structure || editMemberIndex >= static_cast<int>(structure->cookedMembers.size()))
			return nullptr;

		return structure;
	}

	void RecordStructEdit(Reflection::Struct& structure)
	{
		auto& database = Session::Database();

		database.OverridingStructMembers().erase(structure.fullName);
		database.OverrideStructMembers(structure);

		Workspace::Populate(database);
		RefreshAll();
	}

	void AddMembers(Reflection::Struct& structure, const std::vector<Reflection::Member>& members)
	{
		Session::Database().AddMembersAndCook(structure, members);
	}

	std::optional<Reflection::FieldType> MakeFieldType(const bool clickable, const Rml::String& propertyType, const Rml::String& propertyName)
	{
		const auto kind = PropertyKindFromClassName(Rml::StringUtilities::StripWhitespace(propertyType));
		if (kind == PropertyKind::Unknown)
			return std::nullopt;

		const auto name = Rml::StringUtilities::StripWhitespace(propertyName);
		const auto* info = Session::Database().FindType(name);
		const bool isPointer = kind == PropertyKind::ObjectProperty || kind == PropertyKind::ClassProperty;

		Reflection::FieldType type(clickable || info || isPointer, kind, name);
		type.info = info;

		return type;
	}

	void ApplyBitName()
	{
		if (Automation::RefuseWhileToolRuns())
			return;

		auto* structure = DatabaseStruct(editStructName);
		if (!structure)
			return;

		const auto name = Rml::StringUtilities::StripWhitespace(bitName);

		if (!IsValidIdentifier(name))
		{
			editError = "Use a valid C++ name.";
			State::Dirty("edit_error");
			return;
		}

		const auto [isDefined, memberIndex] = structure->cookedMembers[static_cast<size_t>(editMemberIndex)];
		auto member = structure->CookedMember(static_cast<size_t>(editMemberIndex));

		member.name = name;
		member.missed = false;
		member.userEdited = true;
		member.type = Reflection::FieldType(false, PropertyKind::BoolProperty, bitIsBool ? "bool" : "unsigned char");

		if (isDefined)
			structure->definedMembers[static_cast<size_t>(memberIndex)] = member;
		else
			AddMembers(*structure, { member });

		Logger::Log(LogLevel::Info, "EDITWINDOW", "Renamed bit %s:%d in %s to %s", Workspace::Hex(member.offset).c_str(), member.bitOffset, structure->cppName.c_str(), name.c_str());

		State::CloseDialog();
		RecordStructEdit(*structure);
	}

	void ApplyOverride()
	{
		if (Automation::RefuseWhileToolRuns())
			return;

		auto* structure = DatabaseStruct(editStructName);
		if (!structure)
			return;

		const auto member = structure->CookedMember(static_cast<size_t>(editMemberIndex));
		const auto memberStart = static_cast<uint32_t>(member.offset);
		const auto memberEnd = memberStart + static_cast<uint32_t>(member.size);
		const auto fail = [](const Rml::String& message)
		{
			editError = message;
			State::Dirty("edit_error");
		};

		if (overrideRows.empty())
		{
			fail("Add at least one member.");
			return;
		}

		std::vector<Reflection::Member> replacements;

		for (const auto& row : overrideRows)
		{
			if (row.propertyType.empty() || row.propertyName.empty() || row.name.empty())
			{
				fail("Every member needs a property type, property name and name.");
				return;
			}

			const auto offset = ParseHex(row.offset);
			const auto size = ParseHex(row.size);

			if (!offset || !size || *size == 0)
			{
				fail("Offset and size need to be hexadecimal numbers.");
				return;
			}

			if (*offset < memberStart || *offset + *size > memberEnd)
			{
				fail(row.name + " doesn't fit in " + Workspace::Hex(memberStart) + " – " + Workspace::Hex(memberEnd) + ".");
				return;
			}

			auto type = MakeFieldType(row.clickable, row.propertyType, row.propertyName);
			if (!type)
			{
				fail(row.propertyType + " is not a valid property type.");
				return;
			}

			if (useSubtypes)
			{
				for (const auto* subtype : { &row.firstSubtype, &row.secondSubtype })
				{
					if (subtype == &row.secondSubtype && !useTwoSubtypes)
						break;

					if (!subtype->has)
						continue;

					auto subType = MakeFieldType(subtype->clickable, subtype->propertyType, subtype->propertyName);
					if (!subType)
					{
						fail(subtype->propertyType + " is not a valid property type.");
						return;
					}

					type->subTypes.push_back(std::move(*subType));
				}
			}

			replacements.push_back({
				.type = std::move(*type),
				.name = Rml::StringUtilities::StripWhitespace(row.name),
				.offset = static_cast<int>(*offset),
				.size = static_cast<int>(*size),
				.userEdited = true,
			});
		}

		std::ranges::sort(replacements, {}, &Reflection::Member::offset);

		for (size_t index = 1; index < replacements.size(); index++)
		{
			if (replacements[index].offset < replacements[index - 1].offset + replacements[index - 1].size)
			{
				fail(replacements[index].name + " overlaps " + replacements[index - 1].name + ".");
				return;
			}
		}

		AddMembers(*structure, replacements);

		Logger::Log(LogLevel::Info, "EDITWINDOW", "Overrode %s in %s with %zu member%s", member.name.c_str(), structure->cppName.c_str(), replacements.size(), replacements.size() == 1 ? "" : "s");

		State::CloseDialog();
		RecordStructEdit(*structure);
		State::ShowToast("Members defined. Save changes to write StructDefinitions.txt");
	}

	void SavePackage(const std::string& packageName)
	{
		const auto& packages = Session::Database().Packages();
		const auto package = std::ranges::find(packages, packageName, &Reflection::Package::packageName);

		if (package == packages.end() || !SdkGenerator::GeneratePackage(Session::Database(), *package, Session::ProjectDirectory(), Settings::exportOptions))
		{
			State::ShowToast("Couldn't save " + packageName + ".h");
			return;
		}

		State::ShowToast("Saved " + packageName + ".h");
	}

	void EditorAction(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments)
	{
		const auto action = WindowHelpers::ArgumentString(arguments, 0);

		if (action == "back" || action == "forward")
			EditorWindow::StepHistory(action == "back" ? -1 : 1);
		else if (action == "open_package")
			OpenPackage(WindowHelpers::ArgumentString(arguments, 1));
		else if (action == "open_object")
		{
			const auto name = WindowHelpers::ArgumentString(arguments, 1);

			if (Workspace::HasObject(name) || Workspace::FindFunction(name))
				EditorWindow::OpenObject(name);
		}
		else if (action == "select_tab")
		{
			activeTabIndex = WindowHelpers::ArgumentInt(arguments, 1);

			if (const auto* tab = ActiveTab())
				contentsKind = tab->kind;

			contentsFilter.clear();
			RefreshAll();
		}
		else if (action == "close_tab")
		{
			event.StopPropagation();

			const int index = WindowHelpers::ArgumentInt(arguments, 1);
			if (index < 0 || index >= static_cast<int>(tabs.size()))
				return;

			tabs.erase(tabs.begin() + index);

			if (activeTabIndex >= static_cast<int>(tabs.size()) || activeTabIndex > index)
				activeTabIndex--;

			if (activeTabIndex == -1 && !tabs.empty())
				activeTabIndex = 0;

			if (const auto* tab = ActiveTab())
				contentsKind = tab->kind;

			RefreshAll();
		}
		else if (action == "show_all")
		{
			if (auto* tab = ActiveTab())
			{
				const auto kind = WindowHelpers::ArgumentString(arguments, 1);

				NavigateTab(*tab, kind, {});
				contentsKind = kind;
				RefreshAll();
			}
		}
		else if (action == "select_item")
		{
			if (auto* tab = ActiveTab())
			{
				NavigateTab(*tab, WindowHelpers::ArgumentString(arguments, 1), WindowHelpers::ArgumentString(arguments, 2));
				RefreshAll();
			}
		}
		else if (action == "contents_kind")
		{
			const auto kind = WindowHelpers::ArgumentString(arguments, 1);
			const auto* tab = ActiveTab();
			const auto* packageEntry = tab ? Workspace::FindPackage(tab->packageName) : nullptr;

			if (packageEntry && KindCount(*packageEntry, kind) > 0)
			{
				contentsKind = kind;
				contentsFilter.clear();
				RefreshAll();
			}
		}
		else if (action == "edit_member" || action == "edit_bit")
			OpenEditDialog(WindowHelpers::ArgumentString(arguments, 1), WindowHelpers::ArgumentInt(arguments, 2), action == "edit_bit");
		else if (action == "add_override_row")
		{
			const auto* structEntry = Workspace::FindStruct(editStructName);

			if (structEntry)
				overrideRows.push_back(NewOverrideRow(structEntry->members[static_cast<size_t>(editMemberIndex)]));

			State::Dirty("override_rows");
		}
		else if (action == "remove_override_row")
		{
			const int index = WindowHelpers::ArgumentInt(arguments, 1);

			if (index >= 0 && index < static_cast<int>(overrideRows.size()))
				overrideRows.erase(overrideRows.begin() + index);

			State::Dirty("override_rows");
		}
		else if (action == "apply_override")
			ApplyOverride();
		else if (action == "apply_bit")
			ApplyBitName();
		else if (action == "save_package")
		{
			EditorWindow::ClosePackageMenu();
			SavePackage(packageMenuName);
		}
		else if (action == "copy_package_name")
		{
			EditorWindow::ClosePackageMenu();
			State::CopyText(packageMenuName, "Copied package name");
		}
	}

	void PackageMenu(Rml::DataModelHandle model, Rml::Event& event, const Rml::VariantList& arguments)
	{
		if (event.GetParameter<int>("button", 0) != 1)
			return;

		const auto* packageEntry = Workspace::FindPackage(WindowHelpers::ArgumentString(arguments, 0));
		if (!packageEntry)
			return;

		packageMenuVisible = true;
		packageMenuName = packageEntry->name;
		packageMenuSummary = std::format("{} classes · {} structs · {} functions · {} enums", packageEntry->classes.size(), packageEntry->structs.size(), packageEntry->functions.size(), packageEntry->enums.size());

		packageMenuLeft = std::format("{}px", static_cast<int>(event.GetParameter<float>("mouse_x", 0.0f)));
		packageMenuTop = std::format("{}px", static_cast<int>(event.GetParameter<float>("mouse_y", 0.0f)));

		model.DirtyVariable("package_menu_visible");
		model.DirtyVariable("package_menu_name");
		model.DirtyVariable("package_menu_summary");
		model.DirtyVariable("package_menu_left");
		model.DirtyVariable("package_menu_top");
	}

	void RegisterTypes(Rml::DataModelConstructor& constructor)
	{
		if (auto handle = constructor.RegisterStruct<PackageRow>())
		{
			handle.RegisterMember("name", &PackageRow::name);
			handle.RegisterMember("count", &PackageRow::count);
			handle.RegisterMember("selected", &PackageRow::selected);
		}

		if (auto handle = constructor.RegisterStruct<TabView>())
		{
			handle.RegisterMember("name", &TabView::name);
			handle.RegisterMember("selected", &TabView::selected);
		}

		if (auto handle = constructor.RegisterStruct<DetailView>())
		{
			handle.RegisterMember("label", &DetailView::label);
			handle.RegisterMember("value", &DetailView::value);
			handle.RegisterMember("note", &DetailView::note);
			handle.RegisterMember("copy_value", &DetailView::copyValue);
			handle.RegisterMember("copy_toast", &DetailView::copyToast);
		}

		if (auto handle = constructor.RegisterStruct<SegmentView>())
		{
			handle.RegisterMember("left", &SegmentView::left);
			handle.RegisterMember("width", &SegmentView::width);
			handle.RegisterMember("kind", &SegmentView::kind);
		}

		if (auto handle = constructor.RegisterStruct<MemberView>())
		{
			handle.RegisterMember("index", &MemberView::index);
			handle.RegisterMember("offset", &MemberView::offset);
			handle.RegisterMember("name", &MemberView::name);
			handle.RegisterMember("kind", &MemberView::kind);
			handle.RegisterMember("size", &MemberView::size);
			handle.RegisterMember("tokens", &MemberView::tokens);
			handle.RegisterMember("missed", &MemberView::missed);
			handle.RegisterMember("edited", &MemberView::edited);
			handle.RegisterMember("unknown_bit", &MemberView::unknownBit);
			handle.RegisterMember("match", &MemberView::match);
		}

		if (auto handle = constructor.RegisterStruct<EnumItemView>())
		{
			handle.RegisterMember("name", &EnumItemView::name);
			handle.RegisterMember("value", &EnumItemView::value);
			handle.RegisterMember("faint", &EnumItemView::faint);
		}

		if (auto handle = constructor.RegisterStruct<ParamView>())
		{
			handle.RegisterMember("name", &ParamView::name);
			handle.RegisterMember("kind", &ParamView::kind);
			handle.RegisterMember("tokens", &ParamView::tokens);
			handle.RegisterMember("out", &ParamView::out);
		}

		if (auto handle = constructor.RegisterStruct<PrototypeLine>())
			handle.RegisterMember("tokens", &PrototypeLine::tokens);

		constructor.RegisterArray<std::vector<DetailView>>();
		constructor.RegisterArray<std::vector<SegmentView>>();
		constructor.RegisterArray<std::vector<MemberView>>();
		constructor.RegisterArray<std::vector<EnumItemView>>();
		constructor.RegisterArray<std::vector<ParamView>>();
		constructor.RegisterArray<std::vector<PrototypeLine>>();

		if (auto handle = constructor.RegisterStruct<EntryView>())
		{
			handle.RegisterMember("kind", &EntryView::kind);
			handle.RegisterMember("standalone", &EntryView::standalone);
			handle.RegisterMember("title", &EntryView::title);
			handle.RegisterMember("open_name", &EntryView::openName);
			handle.RegisterMember("copy_name", &EntryView::copyName);
			handle.RegisterMember("struct_name", &EntryView::structName);
			handle.RegisterMember("edited_count", &EntryView::editedCount);
			handle.RegisterMember("missed_count", &EntryView::missedCount);
			handle.RegisterMember("chain", &EntryView::chain);
			handle.RegisterMember("full_name", &EntryView::fullName);
			handle.RegisterMember("underlying_type", &EntryView::underlyingType);
			handle.RegisterMember("flags", &EntryView::flags);
			handle.RegisterMember("details", &EntryView::details);
			handle.RegisterMember("has_layout", &EntryView::hasLayout);
			handle.RegisterMember("inherited_width", &EntryView::inheritedWidth);
			handle.RegisterMember("inherited_label", &EntryView::inheritedLabel);
			handle.RegisterMember("size_label", &EntryView::sizeLabel);
			handle.RegisterMember("segments", &EntryView::segments);
			handle.RegisterMember("members", &EntryView::members);
			handle.RegisterMember("empty_text", &EntryView::emptyText);
			handle.RegisterMember("more_text", &EntryView::moreText);
			handle.RegisterMember("items", &EntryView::items);
			handle.RegisterMember("prototype", &EntryView::prototype);
			handle.RegisterMember("params", &EntryView::params);
		}

		if (auto handle = constructor.RegisterStruct<KindTabView>())
		{
			handle.RegisterMember("key", &KindTabView::key);
			handle.RegisterMember("label", &KindTabView::label);
			handle.RegisterMember("count", &KindTabView::count);
			handle.RegisterMember("selected", &KindTabView::selected);
		}

		if (auto handle = constructor.RegisterStruct<ContentsRow>())
		{
			handle.RegisterMember("type", &ContentsRow::type);
			handle.RegisterMember("id", &ContentsRow::id);
			handle.RegisterMember("label", &ContentsRow::label);
			handle.RegisterMember("function", &ContentsRow::function);
			handle.RegisterMember("empty", &ContentsRow::empty);
			handle.RegisterMember("selected", &ContentsRow::selected);
		}

		if (auto handle = constructor.RegisterStruct<OverrideSubtype>())
		{
			handle.RegisterMember("has", &OverrideSubtype::has);
			handle.RegisterMember("clickable", &OverrideSubtype::clickable);
			handle.RegisterMember("property_type", &OverrideSubtype::propertyType);
			handle.RegisterMember("property_name", &OverrideSubtype::propertyName);
		}

		if (auto handle = constructor.RegisterStruct<OverrideRow>())
		{
			handle.RegisterMember("clickable", &OverrideRow::clickable);
			handle.RegisterMember("property_type", &OverrideRow::propertyType);
			handle.RegisterMember("property_name", &OverrideRow::propertyName);
			handle.RegisterMember("first", &OverrideRow::firstSubtype);
			handle.RegisterMember("second", &OverrideRow::secondSubtype);
			handle.RegisterMember("name", &OverrideRow::name);
			handle.RegisterMember("bit", &OverrideRow::bit);
			handle.RegisterMember("offset", &OverrideRow::offset);
			handle.RegisterMember("size", &OverrideRow::size);
		}

		constructor.RegisterArray<std::vector<PackageRow>>();
		constructor.RegisterArray<std::vector<TabView>>();
		constructor.RegisterArray<std::vector<EntryView>>();
		constructor.RegisterArray<std::vector<KindTabView>>();
		constructor.RegisterArray<std::vector<ContentsRow>>();
		constructor.RegisterArray<std::vector<OverrideRow>>();
	}
}

void EditorWindow::Bind(Rml::DataModelConstructor& constructor)
{
	RegisterTypes(constructor);

	constructor.Bind("package_filter", &packageFilter);
	constructor.Bind("package_rows", &packageRows);
	constructor.Bind("package_count_text", &packageCountText);

	constructor.Bind("editor_tabs", &tabViews);
	constructor.BindFunc("has_tab", [](Rml::Variant& value) { value = ActiveTab() != nullptr; });
	constructor.Bind("can_back", &canGoBack);
	constructor.Bind("can_forward", &canGoForward);
	constructor.Bind("crumb_package", &crumbPackage);
	constructor.Bind("crumb_kind", &crumbKind);
	constructor.Bind("crumb_current", &crumbCurrent);
	constructor.Bind("crumb_has_object", &crumbHasObject);
	constructor.BindFunc("crumb_kind_key", [](Rml::Variant& value) { value = ActiveTab() ? ActiveTab()->kind : Rml::String(); });
	constructor.Bind("find_text", &findText);
	constructor.Bind("find_enabled", &findEnabled);
	constructor.Bind("find_count", &findCount);

	constructor.Bind("entries", &entries);
	constructor.Bind("entries_top", &entriesTop);
	constructor.Bind("entries_bottom", &entriesBottom);
	constructor.Bind("viewer_empty_title", &viewerEmptyTitle);
	constructor.Bind("viewer_empty_text", &viewerEmptyText);

	constructor.Bind("contents_title", &contentsTitle);
	constructor.Bind("kind_tabs", &kindTabs);
	constructor.Bind("contents_filter", &contentsFilter);
	constructor.Bind("contents_rows", &visibleContentsRows);

	contentsList.Bind(constructor, "contents_top", "contents_bottom");
	constructor.BindFunc("contents_placeholder", [](Rml::Variant& value) { value = "Filter " + TextHelpers::Lowercase(KindLabel(contentsKind)); });
	constructor.BindFunc("contents_kind", [](Rml::Variant& value) { value = Rml::String(contentsKind); });

	constructor.BindFunc("contents_all_count", [](Rml::Variant& value)
	{
		const auto* tab = ActiveTab();
		const auto* packageEntry = tab ? Workspace::FindPackage(tab->packageName) : nullptr;

		value = packageEntry ? static_cast<int>(KindCount(*packageEntry, contentsKind)) : 0;
	});

	constructor.Bind("package_menu_visible", &packageMenuVisible);
	constructor.Bind("package_menu_name", &packageMenuName);
	constructor.Bind("package_menu_summary", &packageMenuSummary);
	constructor.Bind("package_menu_left", &packageMenuLeft);
	constructor.Bind("package_menu_top", &packageMenuTop);

	constructor.Bind("edit_title", &editTitle);
	constructor.Bind("edit_struct", &editStructName);
	constructor.Bind("edit_error", &editError);
	constructor.Bind("bit_name", &bitName);
	constructor.Bind("bit_placeholder", &bitPlaceholder);
	constructor.Bind("bit_is_bool", &bitIsBool);
	constructor.Bind("override_rows", &overrideRows);
	constructor.Bind("use_subtypes", &useSubtypes);
	constructor.Bind("use_two_subtypes", &useTwoSubtypes);

	constructor.BindEventCallback("editor", &EditorAction);
	constructor.BindEventCallback("package_menu", &PackageMenu);
}

void EditorWindow::Update(Rml::DataModelHandle model)
{
	if (model.IsVariableDirty("package_filter"))
	{
		RefreshPackages();

		model.DirtyVariable("package_rows");
		model.DirtyVariable("package_count_text");
	}

	if (model.IsVariableDirty("contents_filter"))
		RefreshContents();

	const bool contentsChanged = contentsRevision != shownContentsRevision;

	if (contentsList.Update(contentsRows.size()) || contentsChanged)
	{
		visibleContentsRows.assign(contentsRows.begin() + static_cast<std::ptrdiff_t>(contentsList.First()), contentsRows.begin() + static_cast<std::ptrdiff_t>(contentsList.Last()));
		shownContentsRevision = contentsRevision;

		model.DirtyVariable("contents_rows");
	}

	UpdateEntryWindow();

	if (model.IsVariableDirty("find_text"))
	{
		if (auto* tab = ActiveTab(); tab && tab->find != findText)
		{
			tab->find = findText;

			RefreshViewer();

			model.DirtyVariable("entries");
			model.DirtyVariable("find_count");
		}
	}
}

void EditorWindow::Reset()
{
	tabs.clear();
	activeTabIndex = -1;
	contentsKind = "classes";
	packageFilter.clear();
	contentsFilter.clear();
	packageMenuVisible = false;

	RefreshAll();
}

void EditorWindow::OpenObject(const std::string& name)
{
	const auto* packageEntry = Workspace::PackageOf(name);

	if (!packageEntry)
	{
		Logger::Log(LogLevel::Info, "PACKAGEWINDOW", "%s not found! Searching for name is case-sensitive!", name.c_str());
		return;
	}

	OpenPackage(packageEntry->name, KindOfObject(name), name);
}

void EditorWindow::StepHistory(const int direction)
{
	auto* tab = ActiveTab();
	if (!tab)
		return;

	const int targetIndex = tab->historyIndex + direction;
	if (targetIndex < 0 || targetIndex >= static_cast<int>(tab->history.size()))
		return;

	tab->historyIndex = targetIndex;
	tab->kind = tab->history[static_cast<size_t>(targetIndex)].kind;
	tab->item = tab->history[static_cast<size_t>(targetIndex)].item;
	contentsKind = tab->kind;

	RefreshAll();
}

bool EditorWindow::ClosePackageMenu()
{
	if (!packageMenuVisible)
		return false;

	packageMenuVisible = false;
	State::Dirty("package_menu_visible");
	return true;
}
