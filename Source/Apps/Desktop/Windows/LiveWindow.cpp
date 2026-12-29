#include "Apps/Desktop/Windows/LiveWindow.hpp"

#include "Apps/Desktop/Interface.hpp"
#include "Apps/Desktop/Session.hpp"
#include "Apps/Desktop/State.hpp"
#include "Apps/Desktop/VirtualList.hpp"
#include "Apps/Desktop/Windows/EditorWindow.hpp"
#include "Apps/Desktop/Windows/WindowHelpers.hpp"
#include "Apps/Desktop/Workspace.hpp"
#include "Core/Base/EngineName.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Base/TextHelpers.hpp"
#include "Core/Detection/OffsetFinder.hpp"
#include "Core/Live/LiveMemory.hpp"
#include "Core/Live/Values.hpp"
#include "Core/Objects/UClass.hpp"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/StringUtilities.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace
{
	using Workspace::TypeToken;
	using Clock = std::chrono::steady_clock;
	using Block = Live::LiveMemory::MemoryBlock;

	struct Inspector
	{
		std::string id;
		std::string name;
		std::string className;
		uint64_t address = 0;
		std::string origin;
		std::string offsetName;
		uint64_t pointerLocation = 0;
	};

	struct InspectorView
	{
		Rml::String name;
		Rml::String sub;
		bool selected = false;
	};

	struct OptionView
	{
		Rml::String name;
		Rml::String value;
	};

	struct VectorField
	{
		Rml::String label;
		Rml::String key;
		Rml::String value;
	};

	struct LiveRow
	{
		Rml::String type;
		Rml::String key;
		Rml::String indent = "0dp";
		Rml::String offset;
		bool hasTwisty = false;
		bool expanded = false;
		std::vector<TypeToken> tokens;
		Rml::String realClass;
		Rml::String bitSuffix;
		Rml::String name;
		bool nameFaint = false;
		Rml::String label;
		Rml::String summary;
		Rml::String valueKind;
		Rml::String value;
		Rml::String detail;
		std::vector<OptionView> options;
		Rml::String selectWidth = "auto";
		std::vector<VectorField> fields;
		Rml::String color = "transparent";
		bool filterable = false;
		Rml::String filter;
	};

	struct ResultMember
	{
		Rml::String name;
		Rml::String offset;
		Rml::String kind;
		Rml::String type;
		bool selected = false;
	};

	struct ResultGroup
	{
		Rml::String structName;
		Rml::String kind;
		bool selected = false;
		std::vector<ResultMember> members;
	};

	struct Hop
	{
		const Reflection::Member* member = nullptr;
		Reflection::Struct* target = nullptr;
		int index = -1;
	};

	struct SearchNode
	{
		uint64_t address = 0;
		Reflection::Struct* structure = nullptr;
		std::vector<Hop> hops;
	};

	struct PathSearch
	{
		bool running = false;
		Reflection::Struct* target = nullptr;
		const Reflection::Member* targetMember = nullptr;
		uint64_t rootAddress = 0;
		std::deque<SearchNode> queue;
		std::unordered_map<const Reflection::Member*, std::unordered_set<uint64_t>> visitedByRoute;
		std::unordered_map<const Reflection::Member*, size_t> pathsByRoute;
		std::set<std::pair<const Reflection::Member*, uint64_t>> foundTargets;
		size_t checkedObjects = 0;
	};

	struct HopView
	{
		int depth = 0;
		std::vector<TypeToken> tokens;
		Rml::String member;
		Rml::String offset;
		bool inspectable = false;
		bool last = false;
	};

	struct PathView
	{
		Rml::String title;
		Rml::String via;
		Rml::String levels;
		bool expanded = false;
		std::vector<HopView> hops;
	};

	struct EditTarget
	{
		uint64_t address = 0;
		PropertyKind kind = PropertyKind::Unknown;
		int size = 0;
		bool isBit = false;
		int bitOffset = 0;
		Block* block = nullptr;
		int blockOffset = 0;
		std::string shownValue;
	};

	struct OffsetChoice
	{
		std::string name;
		uint64_t location = 0;
	};

	struct ClassInfo
	{
		bool holdsInstances = true;
		std::string name;
		std::vector<std::string> lowercaseChain;
	};

	struct ObjectEntry
	{
		uint64_t address = 0;
		std::string fullName;
		std::string lowercaseName;
		const ClassInfo* classInfo = nullptr;
	};

	struct ObjectView
	{
		Rml::String name;
		Rml::String address;
		int index = 0;
		bool selected = false;
	};

	constexpr int indentStep = 18;
	constexpr int deepIndentStep = 6;
	constexpr int fullIndentDepth = 16;
	constexpr int maximumDepth = 48;
	constexpr int maximumSuperDepth = 64;
	constexpr size_t maximumOuterDepth = 64;
	constexpr int maximumBlockSize = 0x100000;
	constexpr std::string_view worldMapOffset = "WorldSignificanceManagers";
	constexpr int shownContainerElements = 20;
	constexpr int moreContainerElements = 100;
	constexpr int maximumBuildPasses = 6;
	constexpr auto tickInterval = std::chrono::milliseconds(500);
	constexpr auto objectReadBudget = std::chrono::milliseconds(20);
	constexpr int objectsPerClockCheck = 64;
	constexpr auto filterDelay = std::chrono::milliseconds(150);

	const std::unordered_set<std::string, EngineName::Hash, EngineName::Equal> genericGraphTargets{ "UObject", "UClass", "UStruct", "UField", "UFunction", "UEnum" };
	const std::unordered_set<std::string, EngineName::Hash, EngineName::Equal> vectorStructs{ "FVector", "FVector2D", "FVector4", "FRotator", "FQuat", "FIntPoint", "FIntVector" };

	std::unique_ptr<Live::ValueReader> reader;
	std::unique_ptr<Live::LiveMemory> liveMemory;
	Engine* liveEngine = nullptr;
	EngineName::Map<const Reflection::Struct*> structsByPath;
	std::unordered_map<uint64_t, std::string> runtimeClassCache;
	std::unordered_map<const Reflection::Struct*, bool> structEdgeCache;
	std::set<uint64_t> heldBlocks;
	std::set<uint64_t> usedBlocks;
	bool blocksPending = false;
	std::unordered_map<std::string, EditTarget> editTargets;
	std::unordered_map<std::string, uint64_t> locatedMembers;

	std::vector<Inspector> inspectors;
	int activeIndex = -1;
	int inspectorCounter = 0;
	std::set<std::string> expanded;
	std::unordered_map<std::string, int> containerLimits;
	std::unordered_map<std::string, std::string> containerFilters;
	bool guessSuperClass = true;
	bool editingValue = false;
	bool rowsStale = false;
	Clock::time_point nextTickTime;

	std::vector<InspectorView> inspectorViews;
	constexpr float liveRowHeight = 28.0f;
	constexpr float superRowHeight = 30.0f;
	constexpr float liveOverscanRows = 12.0f;
	constexpr float fallbackViewerHeight = 1200.0f;

	constexpr float minimumColumnWidth = 80.0f;
	constexpr float maximumColumnWidth = 1600.0f;

	Rml::String typeColumnFlex = "30 1 0dp";
	Rml::String nameColumnFlex = "26 1 0dp";

	std::vector<LiveRow> liveRows;
	std::vector<LiveRow> visibleLiveRows;
	size_t firstLiveRow = 0;
	size_t lastLiveRow = 0;
	bool liveRowsChanged = false;
	Rml::String liveTop = "0dp";
	Rml::String liveBottom = "0dp";
	Rml::String inspectorName;
	Rml::String inspectorClass;
	Rml::String inspectorKind;
	Rml::String inspectorOrigin;
	Rml::String inspectorAddress;

	Rml::String addTab = "address";
	Rml::String addAddress;
	Rml::String addName;
	int addOffsetIndex = 0;
	Rml::String addDisplayName;
	Rml::String addError;
	std::vector<OptionView> offsetOptions;
	std::vector<OffsetChoice> offsetChoices;
	Rml::String offsetLeadsTo;
	Rml::String offsetPointsTo;
	Rml::String offsetPointsLabel = "Pointer points to";
	Rml::String offsetObjectClass;
	Rml::String addressObjectClass;

	VirtualList objectList("object-list", 29.0f);
	std::vector<uint64_t> objectAddresses;
	size_t objectsRead = 0;
	std::vector<ObjectEntry> objectEntries;
	std::unordered_map<uint64_t, ClassInfo> classInfos;
	std::unordered_map<uint64_t, std::string> outerPaths;
	std::vector<size_t> matchingObjects;
	std::vector<ObjectView> objectViews;
	bool objectRowsChanged = false;
	Rml::String objectFilter;
	Rml::String objectClassFilter;
	std::string appliedFilter;
	std::string appliedClassFilter;
	std::optional<Clock::time_point> filterDueTime;
	Rml::String objectStatus;
	Rml::String pickedObjectClass = "—";
	uint64_t pickedObject = 0;

	Rml::String searchQuery;
	std::vector<ResultGroup> resultGroups;
	Rml::String searchTargetStruct;
	Rml::String searchTargetMember;
	bool searchHasPaths = false;
	int expandedPath = 0;
	constexpr size_t maximumFoundPaths = 12;
	constexpr size_t maximumPathsPerRoute = 2;
	constexpr size_t maximumPathHops = 5;
	constexpr size_t maximumSearchObjects = 200000;
	constexpr int32_t maximumSearchElements = 8192;
	constexpr int maximumSearchBlock = 0x10000;
	constexpr uint64_t minimumUserAddress = 0x10000;
	constexpr uint64_t maximumUserAddress = 0x7FFFFFFFFFFF;
	constexpr auto searchSliceTime = std::chrono::milliseconds(8);

	std::vector<std::vector<Hop>> foundPaths;
	PathSearch pathSearch;
	Rml::String searchStatus;
	std::vector<PathView> pathViews;

	Inspector* ActiveInspector()
	{
		if (activeIndex < 0 || activeIndex >= static_cast<int>(inspectors.size()))
			return nullptr;

		return &inspectors[static_cast<size_t>(activeIndex)];
	}

	Rml::String IndentStyle(const int depth)
	{
		const int fullDepth = std::min(depth, fullIndentDepth);
		const int deepDepth = std::max(depth - fullIndentDepth, 0);

		return std::format("{}dp", fullDepth * indentStep + deepDepth * deepIndentStep);
	}

	Reflection::Struct* FindStruct(const std::string& cppName)
	{
		return reader ? reader->GetLayout().FindStruct(cppName) : nullptr;
	}

	int StructSize(const Reflection::Struct& structure)
	{
		return structure.maxSize > 0 ? structure.maxSize : structure.size;
	}

	std::vector<Reflection::Struct*> SuperChain(Reflection::Struct* structure)
	{
		std::vector<Reflection::Struct*> chain(structure->supers.rbegin(), structure->supers.rend());
		chain.push_back(structure);

		return chain;
	}

	size_t DefinedMemberCount(const Reflection::Struct& structure)
	{
		return static_cast<size_t>(std::ranges::count_if(structure.definedMembers, [](const Reflection::Member& member) { return !member.missed; }));
	}

	void IndexStructs()
	{
		structsByPath.clear();

		for (const auto& package : Session::Database().Packages())
		{
			for (const auto& structure : package.structs)
				structsByPath.emplace(structure.fullName, &structure);

			for (const auto& structure : package.classes)
				structsByPath.emplace(structure.fullName, &structure);
		}
	}

	std::string RuntimeClassName(const uint64_t objectAddress)
	{
		if (!liveEngine || !objectAddress)
			return {};

		const auto objectClass = UObject(liveEngine, objectAddress).Class();
		if (!objectClass)
			return {};

		const auto [cached, inserted] = runtimeClassCache.try_emplace(objectClass.Address());
		if (!inserted)
			return cached->second;

		UStruct current = objectClass;

		for (int depth = 0; current && depth < maximumSuperDepth; depth++)
		{
			if (const auto found = structsByPath.find(current.PathName()); found != structsByPath.end())
			{
				cached->second = found->second->cppName;
				break;
			}

			current = current.Super();
		}

		return cached->second;
	}

	std::string ObjectName(const uint64_t objectAddress)
	{
		return UObject(liveEngine, objectAddress).NameString();
	}

	std::string HookPath(Reflection::Struct* structure, const Reflection::Member& member)
	{
		for (const auto* owner : SuperChain(structure))
		{
			const bool isOwner = std::ranges::any_of(owner->definedMembers, [&member](const Reflection::Member& candidate) { return &candidate == &member; });

			if (isOwner)
				return owner->cppName + "." + member.name;
		}

		return {};
	}

	uint64_t ReadMemberPointer(Reflection::Struct* structure, const Reflection::Member& member, const uint64_t address)
	{
		uint64_t pointer = liveEngine->GetProcess().Read<uint64_t>(address);
		const auto* decryption = liveEngine->GetDecryption();

		if (!decryption || !structure)
			return pointer;

		if (const auto hookPath = HookPath(structure, member); !hookPath.empty())
		{
			const auto pointerBytes = std::span(reinterpret_cast<uint8_t*>(&pointer), sizeof(pointer));
			decryption->ApplyComponents(hookPath, address, pointerBytes, sizeof(pointer));
		}

		return pointer;
	}

	Block* UseBlock(const uint64_t address, const int size)
	{
		if (!address || size <= 0 || size > maximumBlockSize)
			return nullptr;

		auto* block = liveMemory->AddBlock(address, size);
		if (!block)
			return nullptr;

		usedBlocks.insert(address);

		if (!block->IsValid())
			blocksPending = true;

		return block;
	}

	bool IsNumber(const PropertyKind kind)
	{
		switch (kind)
		{
		case PropertyKind::FloatProperty:
		case PropertyKind::DoubleProperty:
		case PropertyKind::ByteProperty:
		case PropertyKind::Int8Property:
		case PropertyKind::Int16Property:
		case PropertyKind::IntProperty:
		case PropertyKind::Int64Property:
		case PropertyKind::UInt16Property:
		case PropertyKind::UInt32Property:
		case PropertyKind::UInt64Property: return true;
		default: return false;
		}
	}

	int NumberSize(const PropertyKind kind)
	{
		switch (kind)
		{
		case PropertyKind::ByteProperty:
		case PropertyKind::Int8Property: return 1;
		case PropertyKind::Int16Property:
		case PropertyKind::UInt16Property: return 2;
		case PropertyKind::FloatProperty:
		case PropertyKind::IntProperty:
		case PropertyKind::UInt32Property: return 4;
		case PropertyKind::DoubleProperty:
		case PropertyKind::Int64Property:
		case PropertyKind::UInt64Property: return 8;
		default: return 0;
		}
	}

	std::string NumberTypeName(const PropertyKind kind)
	{
		switch (kind)
		{
		case PropertyKind::FloatProperty: return "float";
		case PropertyKind::DoubleProperty: return "double";
		case PropertyKind::ByteProperty: return "uint8_t";
		case PropertyKind::Int8Property: return "int8_t";
		case PropertyKind::Int16Property: return "int16_t";
		case PropertyKind::UInt16Property: return "uint16_t";
		case PropertyKind::IntProperty: return "int32_t";
		case PropertyKind::UInt32Property: return "uint32_t";
		case PropertyKind::Int64Property: return "int64_t";
		case PropertyKind::UInt64Property: return "uint64_t";
		default: return {};
		}
	}

	std::string NumberText(const Block& block, const int offset, const PropertyKind kind)
	{
		switch (kind)
		{
		case PropertyKind::FloatProperty: return std::format("{}", block.Read<float>(offset));
		case PropertyKind::DoubleProperty: return std::format("{}", block.Read<double>(offset));
		case PropertyKind::ByteProperty: return std::to_string(block.Read<uint8_t>(offset));
		case PropertyKind::Int8Property: return std::to_string(block.Read<int8_t>(offset));
		case PropertyKind::Int16Property: return std::to_string(block.Read<int16_t>(offset));
		case PropertyKind::UInt16Property: return std::to_string(block.Read<uint16_t>(offset));
		case PropertyKind::IntProperty: return std::to_string(block.Read<int32_t>(offset));
		case PropertyKind::UInt32Property: return std::to_string(block.Read<uint32_t>(offset));
		case PropertyKind::Int64Property: return std::to_string(block.Read<int64_t>(offset));
		case PropertyKind::UInt64Property: return std::to_string(block.Read<uint64_t>(offset));
		default: return {};
		}
	}

	std::string TrimNulls(std::string text)
	{
		while (!text.empty() && text.back() == '\0')
			text.pop_back();

		return text;
	}

	std::string Quoted(const std::string& text)
	{
		return "\"" + text + "\"";
	}

	void AddEditTarget(const std::string& key, const Reflection::Member& member, Block* block, const int offset, const PropertyKind kind, const int size, std::string shownValue)
	{
		editTargets[key] = {
			.address = block->gameAddress + static_cast<uint64_t>(offset),
			.kind = kind,
			.size = size,
			.isBit = member.isBit,
			.bitOffset = member.bitOffset,
			.block = block,
			.blockOffset = offset,
			.shownValue = std::move(shownValue),
		};
	}

	bool WriteBytes(const EditTarget& target, const void* data, const size_t size)
	{
		if (!State::process || !State::process->Write(target.address, data, size))
		{
			Logger::Log(LogLevel::Error, "LIVE", "Couldn't write %zu bytes to 0x%llX", size, static_cast<unsigned long long>(target.address));
			State::ShowToast("Couldn't write to the game");
			return false;
		}

		if (target.block && target.blockOffset >= 0 && static_cast<size_t>(target.blockOffset) + size <= target.block->buffer.size())
			std::memcpy(target.block->buffer.data() + target.blockOffset, data, size);

		Logger::Log(LogLevel::Info, "LIVE", "Wrote %zu bytes to 0x%llX", size, static_cast<unsigned long long>(target.address));
		return true;
	}

	template <typename T>
	bool WriteParsed(const EditTarget& target, const std::string_view text)
	{
		T value{};
		const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);

		if (error != std::errc() || end != text.data() + text.size())
		{
			State::ShowToast("\"" + std::string(text) + "\" isn't a valid " + NumberTypeName(target.kind));
			return false;
		}

		return WriteBytes(target, &value, sizeof(T));
	}

	bool WriteNumber(const EditTarget& target, const std::string& text)
	{
		const auto trimmed = Rml::StringUtilities::StripWhitespace(text);

		switch (target.kind)
		{
		case PropertyKind::FloatProperty: return WriteParsed<float>(target, trimmed);
		case PropertyKind::DoubleProperty: return WriteParsed<double>(target, trimmed);
		case PropertyKind::ByteProperty: return WriteParsed<uint8_t>(target, trimmed);
		case PropertyKind::Int8Property: return WriteParsed<int8_t>(target, trimmed);
		case PropertyKind::Int16Property: return WriteParsed<int16_t>(target, trimmed);
		case PropertyKind::UInt16Property: return WriteParsed<uint16_t>(target, trimmed);
		case PropertyKind::IntProperty: return WriteParsed<int32_t>(target, trimmed);
		case PropertyKind::UInt32Property: return WriteParsed<uint32_t>(target, trimmed);
		case PropertyKind::Int64Property: return WriteParsed<int64_t>(target, trimmed);
		case PropertyKind::UInt64Property: return WriteParsed<uint64_t>(target, trimmed);
		default: return false;
		}
	}

	bool WriteBool(const EditTarget& target, const bool checked)
	{
		if (!target.isBit)
		{
			const uint8_t value = checked ? 1 : 0;
			return WriteBytes(target, &value, sizeof(value));
		}

		if (!State::process)
			return false;

		const auto mask = static_cast<uint8_t>(1u << target.bitOffset);
		const auto current = State::process->Read<uint8_t>(target.address);
		const auto value = static_cast<uint8_t>(checked ? current | mask : current & ~mask);

		return WriteBytes(target, &value, sizeof(value));
	}

	bool WriteEnum(const EditTarget& target, const std::string& text)
	{
		int64_t value = 0;
		const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);

		if (error != std::errc() || target.size <= 0 || target.size > static_cast<int>(sizeof(value)))
			return false;

		return WriteBytes(target, &value, static_cast<size_t>(target.size));
	}

	void BuildStructRows(Reflection::Struct* structure, Block* block, int baseOffset, const std::string& key, int depth);

	void BuildObjectRows(Reflection::Struct* structure, const uint64_t objectAddress, const std::string& key, const int depth)
	{
		auto* block = UseBlock(objectAddress, StructSize(*structure));

		if (!block)
		{
			liveRows.push_back({ .type = "message", .indent = IndentStyle(depth), .label = "Could not load memory block for " + structure->cppName });
			return;
		}

		BuildStructRows(structure, block, 0, key, depth);
	}

	int ContainerLimit(const std::string& key)
	{
		const auto found = containerLimits.find(key);

		return found == containerLimits.end() ? shownContainerElements : found->second;
	}

	void AddMoreRow(const std::string& key, const int depth, const int shown, const int count, const bool filtered = false)
	{
		if (shown >= count)
			return;

		liveRows.push_back({
			.type = "more",
			.key = key + ":more",
			.indent = IndentStyle(depth),
			.label = std::format("Show {} more ({} of {} {} shown)", std::min(moreContainerElements, count - shown), shown, count, filtered ? "matches" : "elements"),
		});
	}

	std::string ContainerFilter(const std::string& key)
	{
		const auto found = containerFilters.find(key);

		return found == containerFilters.end() ? std::string() : TextHelpers::Lowercase(found->second);
	}

	void ShowContainerFilter(LiveRow& row, const std::string& key, const bool isExpanded)
	{
		row.filterable = isExpanded;

		if (const auto filterText = containerFilters.find(key); filterText != containerFilters.end())
			row.filter = filterText->second;
	}

	void AddFilterResultRows(const std::string& key, const int depth, const int matchCount, const int limit)
	{
		if (matchCount == 0)
			liveRows.push_back({ .type = "message", .indent = IndentStyle(depth), .label = "No elements match the filter" });

		AddMoreRow(key, depth, std::min(matchCount, limit), matchCount, true);
	}

	bool RowMatches(const LiveRow& row, const std::string& filter)
	{
		for (const auto* text : { &row.detail, &row.realClass, &row.value, &row.label, &row.summary })
		{
			if (TextHelpers::Lowercase(*text).find(filter) != std::string::npos)
				return true;
		}

		return false;
	}

	void BuildMemberRows(const Reflection::Member& member, Block* block, int baseOffset, const std::string& key, int depth, int elementIndex = -1);

	void FillPointerRow(LiveRow& row, const Reflection::Member& member, const Block& block, const int offset, const int depth)
	{
		const auto pointer = block.Read<uint64_t>(offset);

		if (!pointer)
		{
			row.valueKind = "null";
			row.value = "nullptr";
			liveRows.push_back(std::move(row));
			return;
		}

		std::string declaredName = member.type.name;

		if (member.type.kind == PropertyKind::ClassProperty)
			declaredName = "UClass";
		else if (member.type.kind == PropertyKind::InterfaceProperty)
			declaredName = member.type.subTypes.empty() ? "UObject" : member.type.subTypes[0].name;

		const auto runtimeName = RuntimeClassName(pointer);
		auto* structure = FindStruct(guessSuperClass && !runtimeName.empty() ? runtimeName : declaredName);
		const auto key = row.key;
		const bool isExpanded = structure && expanded.contains(key);

		row.hasTwisty = structure != nullptr;
		row.expanded = isExpanded;
		row.realClass = !runtimeName.empty() && runtimeName != declaredName ? "→ " + runtimeName : "";
		row.valueKind = "address";
		row.value = Workspace::ShortHex(pointer);
		row.detail = ObjectName(pointer);

		liveRows.push_back(std::move(row));

		if (isExpanded)
			BuildObjectRows(structure, pointer, key, depth + 1);
	}

	void FillArrayRows(LiveRow& row, const Reflection::Member& member, const Block& block, const int offset, const int depth)
	{
		const auto header = Live::ParseArrayHeader(block.Bytes(offset, Live::arrayHeaderSize));

		if (!header || member.type.subTypes.size() != 1)
		{
			row.valueKind = "error";
			row.value = "Invalid array header";
			liveRows.push_back(std::move(row));
			return;
		}

		const auto key = row.key;
		const bool isExpanded = header->count > 0 && expanded.contains(key);

		row.hasTwisty = header->count > 0;
		row.expanded = isExpanded;
		row.valueKind = "pointer";
		row.value = header->count ? std::format("Count: {} · {}", header->count, Workspace::ShortHex(header->data)) : "Count: 0";
		ShowContainerFilter(row, key, isExpanded);

		liveRows.push_back(std::move(row));

		if (!isExpanded)
			return;

		const auto& elementType = member.type.subTypes[0];
		const auto stride = reader->GetLayout().TypeSize(elementType);

		if (stride <= 0 || stride > Live::maxContainerElementSize)
		{
			liveRows.push_back({ .type = "message", .indent = IndentStyle(depth + 1), .label = "Unknown element size for " + elementType.name });
			return;
		}

		const auto filter = ContainerFilter(key);
		const auto limit = ContainerLimit(key);
		const auto read = filter.empty() ? std::min(header->count, limit) : std::min(header->count, maximumBlockSize / stride);

		auto* elements = UseBlock(header->data, read * stride);

		if (!elements)
		{
			liveRows.push_back({ .type = "message", .indent = IndentStyle(depth + 1), .label = "Could not load memory block for the array" });
			return;
		}

		int matchCount = 0;

		for (int index = 0; index < read; index++)
		{
			Reflection::Member element;
			element.type = elementType;
			element.name = member.name;
			element.offset = index * stride;
			element.size = stride;
			element.arrayDim = 1;

			const auto rowStart = liveRows.size();

			BuildMemberRows(element, elements, 0, key + "[" + std::to_string(index) + "]", depth + 1, index);

			if (filter.empty())
				continue;

			const bool matches = rowStart < liveRows.size() && RowMatches(liveRows[rowStart], filter);

			if (matches)
				matchCount++;

			if (!matches || matchCount > limit)
				liveRows.resize(rowStart);
		}

		if (filter.empty())
		{
			AddMoreRow(key, depth + 1, read, header->count);
			return;
		}

		AddFilterResultRows(key, depth + 1, matchCount, limit);
	}

	void FillSparseRows(LiveRow& row, const Reflection::Member& member, const Block& block, const int offset, const int depth)
	{
		const bool isCompact = reader->GetLayout().TypeSize(member.type) == Reflection::compactContainerSize;
		const auto header =
			isCompact ? Live::ParseCompactHeader(block.Bytes(offset, Reflection::compactContainerSize)) : Live::ParseSparseHeader(block.Bytes(offset, Live::sparseHeaderSize), block.gameAddress + static_cast<uint64_t>(offset));
		const auto layout = Live::ComputeSparseLayout(reader->GetLayout(), member.type);
		const bool isMap = member.type.kind == PropertyKind::MapProperty;

		if (!header || !layout || member.type.subTypes.size() != (isMap ? 2u : 1u))
		{
			row.valueKind = "error";
			row.value = header ? "Unknown element layout" : "Invalid container header";
			liveRows.push_back(std::move(row));
			return;
		}

		const auto key = row.key;
		const bool isExpanded = header->count > 0 && expanded.contains(key);

		row.hasTwisty = header->count > 0;
		row.expanded = isExpanded;
		row.valueKind = "pointer";
		row.value = std::format("Count: {}", header->count);

		ShowContainerFilter(row, key, isExpanded);

		liveRows.push_back(std::move(row));

		if (!isExpanded)
			return;

		const auto filter = ContainerFilter(key);
		const auto limit = ContainerLimit(key);
		const auto slotCount = header->slots.count;
		const auto shownSlots = filter.empty() ? std::min(slotCount, limit) : std::min(slotCount, maximumBlockSize / layout->stride);
		const auto flagsSize = Live::AllocationFlagsSize(slotCount);
		auto* flags = isCompact ? nullptr : UseBlock(header->allocationFlags, flagsSize);
		auto* slots = UseBlock(header->slots.data, shownSlots * layout->stride);

		if ((!isCompact && !flags) || !slots)
		{
			liveRows.push_back({ .type = "message", .indent = IndentStyle(depth + 1), .label = "Could not load memory block for the container" });
			return;
		}

		if ((flags && !flags->IsValid()) || !slots->IsValid())
			return;

		const auto flagBytes = flags ? flags->Bytes(0, flagsSize) : std::span<const std::byte>();

		int matchCount = 0;

		for (int slot = 0; slot < shownSlots; slot++)
		{
			if (!isCompact && !Live::IsSlotAllocated(flagBytes, slot))
				continue;

			const auto slotKey = key + "[" + std::to_string(slot) + "]";
			const auto keyRow = liveRows.size();
			auto valueRow = keyRow;

			Reflection::Member element;
			element.type = member.type.subTypes[0];
			element.name = isMap ? "Key" : member.name;
			element.offset = slot * layout->stride;
			element.size = reader->GetLayout().TypeSize(element.type);
			element.arrayDim = 1;

			BuildMemberRows(element, slots, 0, slotKey, depth + 1, slot);

			if (isMap)
			{
				Reflection::Member value;
				value.type = member.type.subTypes[1];
				value.name = "Value";
				value.offset = slot * layout->stride + layout->valueOffset;
				value.size = reader->GetLayout().TypeSize(value.type);
				value.arrayDim = 1;

				valueRow = liveRows.size();

				BuildMemberRows(value, slots, 0, slotKey + "v", depth + 1, slot);
			}

			if (filter.empty())
				continue;

			const bool keyMatches = keyRow < liveRows.size() && RowMatches(liveRows[keyRow], filter);
			const bool valueMatches = isMap && valueRow < liveRows.size() && RowMatches(liveRows[valueRow], filter);
			const bool slotMatches = keyMatches || valueMatches;

			if (slotMatches)
				matchCount++;

			if (!slotMatches || matchCount > limit)
				liveRows.resize(keyRow);
		}

		if (filter.empty())
		{
			AddMoreRow(key, depth + 1, shownSlots, slotCount);
			return;
		}

		AddFilterResultRows(key, depth + 1, matchCount, limit);
	}

	bool FillVectorRow(LiveRow& row, Reflection::Struct* structure, Block* block, const int offset)
	{
		if (!vectorStructs.contains(structure->cppName))
			return false;

		std::vector<const Reflection::Member*> components;

		for (const auto& component : structure->definedMembers)
		{
			if (component.missed)
				continue;

			if (!IsNumber(component.type.kind))
				return false;

			components.push_back(&component);
		}

		row.valueKind = "vector";

		for (size_t index = 0; index < components.size(); index++)
		{
			const auto& component = *components[index];
			const auto fieldKey = row.key + "#" + std::to_string(index);
			const auto fieldOffset = offset + component.offset;

			auto value = NumberText(*block, fieldOffset, component.type.kind);

			AddEditTarget(fieldKey, component, block, fieldOffset, component.type.kind, NumberSize(component.type.kind), value);
			row.fields.push_back({ component.name, fieldKey, std::move(value) });
		}

		return true;
	}

	void FillStructRows(LiveRow& row, const Reflection::Member& member, Block* block, const int offset, const int depth)
	{
		auto* structure = FindStruct(member.type.name);

		if (!structure)
		{
			row.valueKind = "error";
			row.value = "Struct not found in the SDK";
			liveRows.push_back(std::move(row));
			return;
		}

		if (FillVectorRow(row, structure, block, offset))
		{
			liveRows.push_back(std::move(row));
			return;
		}

		if (EngineName::Equals(structure->cppName, "FLinearColor"))
		{
			const auto toByte = [](const float channel) { return static_cast<int>(std::clamp(channel, 0.0f, 1.0f) * 255.0f + 0.5f); };

			const auto red = block->Read<float>(offset);
			const auto green = block->Read<float>(offset + 4);
			const auto blue = block->Read<float>(offset + 8);
			const auto alpha = block->Read<float>(offset + 12);

			row.valueKind = "color";
			row.color = std::format("#{:02x}{:02x}{:02x}{:02x}", toByte(red), toByte(green), toByte(blue), toByte(alpha));
			row.value = std::format("{:.2f}, {:.2f}, {:.2f}, {:.2f}", red, green, blue, alpha);
			liveRows.push_back(std::move(row));
			return;
		}

		const auto key = row.key;
		const bool isExpanded = expanded.contains(key);

		row.hasTwisty = true;
		row.expanded = isExpanded;
		row.valueKind = "faint";
		row.value = std::format("{} members", DefinedMemberCount(*structure));

		liveRows.push_back(std::move(row));

		if (isExpanded)
			BuildStructRows(structure, block, offset, key, depth + 1);
	}

	std::string EnumEntryLabel(const std::string& entryName, const std::string& enumName)
	{
		if (const auto scope = entryName.rfind("::"); scope != std::string::npos)
			return entryName.substr(scope + 2);

		const auto prefix = enumName + "__";

		if (entryName.starts_with(prefix) && entryName.size() > prefix.size())
			return entryName.substr(prefix.size());

		return entryName;
	}

	void FillEnumRow(LiveRow& row, const Reflection::Member& member, Block* block, const int offset, const Reflection::Enum& enumInfo)
	{
		const auto size = std::clamp(reader->GetLayout().MemberElementSize(member), 1, static_cast<int>(sizeof(uint64_t)));

		uint64_t rawValue = 0;
		std::memcpy(&rawValue, block->Bytes(offset, size).data(), static_cast<size_t>(size));

		const Live::EnumValue enumValue(*reader, enumInfo.cppName, rawValue, size);
		const auto current = std::to_string(enumValue.GetValue());

		row.valueKind = "enum";
		row.value = current;

		for (const auto& [entryName, entryValue] : enumInfo.members)
			row.options.push_back({ EnumEntryLabel(entryName, enumInfo.cppName), std::to_string(entryValue) });

		if (std::ranges::find(row.options, current, &OptionView::value) == row.options.end())
			row.options.push_back({ enumValue.ToString(), current });

		constexpr float monoCharacterWidth = 11.5f * 0.6f;
		constexpr float selectChrome = 38.0f;
		constexpr float minimumSelectWidth = 120.0f;
		constexpr float maximumSelectWidth = 560.0f;

		const auto longestName = std::ranges::max(row.options, {}, [](const OptionView& option) { return option.name.size(); }).name.size();
		const auto selectWidth = std::clamp(static_cast<float>(longestName) * monoCharacterWidth + selectChrome, minimumSelectWidth, maximumSelectWidth);

		row.selectWidth = std::format("{:.0f}dp", std::ceil(selectWidth));

		AddEditTarget(row.key, member, block, offset, PropertyKind::EnumProperty, size, current);
	}

	void FillWeakRow(LiveRow& row, const Reflection::Member& member, const Block& block, const int offset)
	{
		const auto reference = block.Read<Live::WeakObjectReference>(offset);

		row.valueKind = "pointer";
		row.value = std::format("ObjectIndex {} · Serial {}", reference.objectIndex, reference.serialNumber);

		if (member.type.kind == PropertyKind::WeakObjectProperty && reference.objectIndex >= liveEngine->Objects().Count())
			liveEngine->RefreshObjects();

		if (member.type.kind == PropertyKind::WeakObjectProperty && reference.objectIndex > 0 && reference.objectIndex < liveEngine->Objects().Count())
		{
			if (const auto object = liveEngine->ObjectAt(reference.objectIndex))
				row.detail = object.NameString();
		}
	}

	void BuildMemberRows(const Reflection::Member& member, Block* block, const int baseOffset, const std::string& key, const int depth, const int elementIndex)
	{
		const int offset = baseOffset + member.offset;
		const auto& type = member.type;

		LiveRow row{
			.type = "member",
			.key = key,
			.indent = IndentStyle(depth),
			.offset = elementIndex >= 0 ? std::format("[{}]", elementIndex) : "+" + Workspace::Hex(static_cast<uint64_t>(member.offset)) + (member.isBit ? ":" + std::to_string(member.bitOffset) : ""),
			.tokens = Workspace::TypeTokens(member.isBit ? "bool" : type.ToCpp(false)),
			.bitSuffix = member.isBit ? " : 1" : "",
			.name = member.name,
			.nameFaint = elementIndex >= 0,
		};

		if (member.arrayDim > 1)
		{
			const bool isExpanded = expanded.contains(key);
			const auto elementSize = reader->GetLayout().MemberElementSize(member);

			row.name = std::format("{}[{}]", member.name, member.arrayDim);
			row.hasTwisty = true;
			row.expanded = isExpanded;
			row.valueKind = "faint";
			row.value = std::format("{} elements", member.arrayDim);

			liveRows.push_back(std::move(row));

			if (!isExpanded)
				return;

			for (int index = 0; index < member.arrayDim; index++)
			{
				auto element = member;
				element.offset = member.offset + index * elementSize;
				element.size = elementSize;
				element.arrayDim = 1;

				BuildMemberRows(element, block, baseOffset, key + "[" + std::to_string(index) + "]", depth + 1, index);
			}

			return;
		}

		if (!block->IsValid())
		{
			row.valueKind = "faint";
			row.value = "…";
			liveRows.push_back(std::move(row));
			return;
		}

		if (member.isBit || type.kind == PropertyKind::BoolProperty)
		{
			const auto byte = block->Read<uint8_t>(offset);
			const bool value = member.isBit ? (byte & (1u << member.bitOffset)) != 0 : byte != 0;

			row.valueKind = "bool";
			row.value = value ? "true" : "false";

			AddEditTarget(key, member, block, offset, PropertyKind::BoolProperty, 1, row.value);
			liveRows.push_back(std::move(row));
			return;
		}

		switch (type.kind)
		{
		case PropertyKind::ObjectProperty:
		case PropertyKind::ClassProperty:
		case PropertyKind::InterfaceProperty: FillPointerRow(row, member, *block, offset, depth); return;

		case PropertyKind::ArrayProperty: FillArrayRows(row, member, *block, offset, depth); return;

		case PropertyKind::SetProperty:
		case PropertyKind::MapProperty: FillSparseRows(row, member, *block, offset, depth); return;

		case PropertyKind::StructProperty: FillStructRows(row, member, block, offset, depth); return;

		case PropertyKind::NameProperty:
			row.valueKind = "string";
			row.value = Quoted(reader->DecodeFName(block->Bytes(offset, reader->GetLayout().NameSize()), block->gameAddress + static_cast<uint64_t>(offset)));
			break;

		case PropertyKind::StrProperty:
		case PropertyKind::TextProperty:
		{
			std::string text;

			if (type.name == "FText")
				text = reader->ReadFText(block->gameAddress + static_cast<uint64_t>(offset));
			else if (const auto header = Live::ParseArrayHeader(block->Bytes(offset, Live::arrayHeaderSize)))
				text = reader->ReadUtf16(header->data, std::min(header->count, Live::maxStringLength));

			row.valueKind = "string";
			row.value = Quoted(TrimNulls(std::move(text)));
			break;
		}

		case PropertyKind::WeakObjectProperty:
		case PropertyKind::SoftObjectProperty:
		case PropertyKind::SoftClassProperty:
		case PropertyKind::LazyObjectProperty: FillWeakRow(row, member, *block, offset); break;

		default:
			if (const auto* enumInfo = reader->GetLayout().FindEnum(Live::EnumNameOf(type)))
			{
				FillEnumRow(row, member, block, offset, *enumInfo);
				break;
			}

			if (IsNumber(type.kind))
			{
				row.valueKind = "number";
				row.value = NumberText(*block, offset, type.kind);

				AddEditTarget(key, member, block, offset, type.kind, NumberSize(type.kind), row.value);
				break;
			}

			row.valueKind = "faint";
			row.value = "—";
			break;
		}

		liveRows.push_back(std::move(row));
	}

	int HookedComponentSize(const Reflection::Member& member)
	{
		constexpr int maximumHookedSize = 8;

		if (member.type.kind != PropertyKind::StructProperty)
		{
			const int size = reader->GetLayout().MemberElementSize(member);

			return size > 0 && size <= maximumHookedSize ? size : 0;
		}

		const bool isTransform = EngineName::Equals(member.type.name, "FTransform");

		if (!isTransform && !vectorStructs.contains(member.type.name))
			return 0;

		auto* vector = FindStruct(isTransform ? "FVector" : member.type.name);
		if (!vector)
			return 0;

		for (const auto* owner : SuperChain(vector))
		{
			for (const auto& component : owner->definedMembers)
			{
				if (!component.missed && IsNumber(component.type.kind))
					return NumberSize(component.type.kind);
			}
		}

		return 0;
	}

	std::optional<Block> DecryptedBlock(const Reflection::Member& member, const Block& block, const int offset, const std::string& hookPath)
	{
		const auto* decryption = liveEngine->GetDecryption();
		const int size = reader->GetLayout().MemberStorageSize(member);
		const auto bytes = block.Bytes(offset, size);

		if (!block.IsValid() || size <= 0 || bytes.empty())
			return std::nullopt;

		Block decrypted;
		decrypted.gameAddress = block.gameAddress + static_cast<uint64_t>(offset);
		decrypted.buffer.assign(bytes.begin(), bytes.end());
		decrypted.updateTimeStamp = block.updateTimeStamp;

		if (member.type.kind == PropertyKind::ArrayProperty)
		{
			constexpr int pointerSize = sizeof(uint64_t);

			if (!decryption->HasArrayHook(hookPath) || size < Live::arrayHeaderSize)
				return std::nullopt;

			auto data = decrypted.Read<uint64_t>(0);
			auto count = decrypted.Read<int32_t>(pointerSize);
			auto capacity = decrypted.Read<int32_t>(pointerSize + 4);

			decryption->ApplyArray(hookPath, decrypted.gameAddress, pointerSize, data, count, capacity);

			decrypted.Write(0, data);
			decrypted.Write(pointerSize, count);
			decrypted.Write(pointerSize + 4, capacity);

			return decrypted;
		}

		const int componentSize = HookedComponentSize(member);

		if (!componentSize || !decryption->HasMemberHook(hookPath))
			return std::nullopt;

		const auto decryptedBytes = std::span(reinterpret_cast<uint8_t*>(decrypted.buffer.data()), decrypted.buffer.size());
		decryption->ApplyComponents(hookPath, decrypted.gameAddress, decryptedBytes, componentSize);

		return decrypted;
	}

	void MakeReadOnly(LiveRow& row)
	{
		if (row.valueKind == "vector")
		{
			row.value.clear();

			for (const auto& field : row.fields)
				row.value += (row.value.empty() ? "" : ", ") + field.label + " " + field.value;

			row.fields.clear();
		}
		else if (row.valueKind == "enum")
		{
			const auto selected = std::ranges::find(row.options, row.value, &OptionView::value);

			if (selected != row.options.end())
				row.value = selected->name;

			row.options.clear();
		}
		else if (row.valueKind != "number" && row.valueKind != "bool")
		{
			return;
		}

		row.valueKind = "pointer";
	}

	void BuildHookedRows(const Reflection::Member& member, Block* block, const int baseOffset, const std::string& hookPath, const std::string& key, const int depth)
	{
		auto decrypted = DecryptedBlock(member, *block, baseOffset + member.offset, hookPath);

		if (!decrypted)
		{
			BuildMemberRows(member, block, baseOffset, key, depth);
			return;
		}

		const auto firstRow = liveRows.size();

		BuildMemberRows(member, &*decrypted, -member.offset, key, depth);

		std::unordered_set<std::string> decryptedKeys;

		std::erase_if(editTargets, [&](const auto& entry)
		{
			if (entry.second.block != &*decrypted)
				return false;

			decryptedKeys.insert(entry.first);
			return true;
		});

		for (auto index = firstRow; index < liveRows.size(); index++)
		{
			auto& row = liveRows[index];
			const bool ownsField = !row.fields.empty() && decryptedKeys.contains(row.fields.front().key);

			if (ownsField || decryptedKeys.contains(row.key))
				MakeReadOnly(row);
		}
	}

	bool BuildLocatedRows(Reflection::Member member, const uint64_t objectAddress, const int objectSize, const std::string& hookPath, const std::string& key, const int depth)
	{
		const auto [located, isNew] = locatedMembers.try_emplace(std::format("{}@{:X}", hookPath, objectAddress));

		if (isNew)
			located->second = liveEngine->GetDecryption()->LocateMember(hookPath, objectAddress);

		const uint64_t memberAddress = located->second;

		if (hookPath == Decryption::relativeLocationPath && FindStruct("FVector"))
			member.type = Reflection::FieldType(true, PropertyKind::StructProperty, "FVector");

		member.arrayDim = 1;
		member.size = reader->GetLayout().TypeSize(member.type);

		auto* block = UseBlock(memberAddress, member.size);
		if (!block)
			return false;

		const auto rowIndex = liveRows.size();
		const bool insideObject = memberAddress >= objectAddress && memberAddress - objectAddress < static_cast<uint64_t>(objectSize);

		member.offset = 0;
		BuildHookedRows(member, block, 0, hookPath, key, depth);

		if (rowIndex < liveRows.size())
			liveRows[rowIndex].offset = insideObject ? "+" + Workspace::Hex(memberAddress - objectAddress) : "hook";

		return true;
	}

	void BuildDeclaredRows(const Reflection::Struct& owner, const Reflection::Member& member, Block* block, const int baseOffset, const std::string& key, const int depth)
	{
		const auto* decryption = liveEngine->GetDecryption();

		if (!decryption)
		{
			BuildMemberRows(member, block, baseOffset, key, depth);
			return;
		}

		const auto hookPath = owner.cppName + "." + member.name;
		const auto objectAddress = block->gameAddress + static_cast<uint64_t>(baseOffset);

		if (decryption->HasAddressHook(hookPath) && BuildLocatedRows(member, objectAddress, StructSize(owner), hookPath, key, depth))
			return;

		BuildHookedRows(member, block, baseOffset, hookPath, key, depth);
	}

	void BuildStructRows(Reflection::Struct* structure, Block* block, const int baseOffset, const std::string& key, const int depth)
	{
		if (depth > maximumDepth)
		{
			liveRows.push_back({ .type = "message", .indent = IndentStyle(depth), .label = "Max recursion depth reached" });
			return;
		}

		const auto chain = SuperChain(structure);

		for (auto* chainStruct : chain)
		{
			const bool ownStruct = chainStruct == structure;
			const auto groupKey = key + "/@" + chainStruct->cppName;

			if (chain.size() > 1)
			{
				const bool isExpanded = ownStruct ? !expanded.contains(groupKey + ":closed") : expanded.contains(groupKey);

				liveRows.push_back({
					.type = "super",
					.key = ownStruct ? groupKey + ":closed" : groupKey,
					.indent = IndentStyle(depth),
					.hasTwisty = true,
					.expanded = isExpanded,
					.label = chainStruct->cppName,
					.summary =
						std::format("{} members · {} – {}", DefinedMemberCount(*chainStruct), Workspace::ShortHex(static_cast<uint64_t>(chainStruct->InheritedSize())), Workspace::ShortHex(static_cast<uint64_t>(StructSize(*chainStruct)))),
				});

				if (!isExpanded)
					continue;
			}

			for (const auto& member : chainStruct->definedMembers)
			{
				if (!member.missed)
					BuildDeclaredRows(*chainStruct, member, block, baseOffset, key + "/" + member.name, chain.size() > 1 ? depth + 1 : depth);
			}
		}
	}

	uint64_t OffsetTarget(const std::string_view offsetName, const uint64_t location)
	{
		if (offsetName != worldMapOffset)
		{
			const auto pointer = liveEngine->GetProcess().Read<uint64_t>(location);

			if (offsetName == "GWorld")
				return liveEngine->Decrypt(DecryptionPoint::GWorld, pointer, location);

			if (offsetName == "GEngine")
				return liveEngine->Decrypt(DecryptionPoint::GEngine, pointer, location);

			return pointer;
		}

		const auto worlds = OffsetFinder::SignificanceMapWorlds(*liveEngine, location);

		return worlds.empty() ? 0 : worlds.front().first;
	}

	void FollowInspector(Inspector& inspector)
	{
		if (!inspector.pointerLocation)
			return;

		const auto pointer = OffsetTarget(inspector.offsetName, inspector.pointerLocation);
		if (pointer == inspector.address)
			return;

		inspector.address = pointer;

		if (auto className = RuntimeClassName(pointer); !className.empty())
			inspector.className = std::move(className);
	}

	void RefreshInspectors()
	{
		inspectorViews.clear();

		for (size_t index = 0; index < inspectors.size(); index++)
		{
			const auto& inspector = inspectors[index];
			const auto where = inspector.origin.empty() ? Workspace::ShortHex(inspector.address) : inspector.origin;

			inspectorViews.push_back({ inspector.name, inspector.className + " · " + where, static_cast<int>(index) == activeIndex });
		}
	}

	void BuildRowsOnce()
	{
		liveRows.clear();
		editTargets.clear();
		usedBlocks.clear();
		blocksPending = false;

		auto* inspector = ActiveInspector();

		if (inspector && reader)
		{
			FollowInspector(*inspector);

			inspectorName = inspector->name;
			inspectorClass = inspector->className;
			inspectorKind = inspector->origin.empty() ? "address" : "offset";
			inspectorOrigin = inspector->origin;
			inspectorAddress = Workspace::ShortHex(inspector->address);

			if (auto* structure = FindStruct(inspector->className); !structure)
				liveRows.push_back({ .type = "message", .indent = IndentStyle(0), .label = inspector->className + " isn't in the SDK" });
			else if (!inspector->address)
				liveRows.push_back({ .type = "message", .indent = IndentStyle(0), .label = "The pointer is null right now" });
			else
				BuildObjectRows(structure, inspector->address, inspector->id, 0);
		}
		else if (inspector)
		{
			liveRows.push_back({ .type = "message", .indent = IndentStyle(0), .label = "The live editor isn't running" });
		}

		if (!liveMemory)
			return;

		for (const auto address : heldBlocks)
		{
			if (!usedBlocks.contains(address))
				liveMemory->FreeBlock(address);
		}

		heldBlocks = usedBlocks;
	}

	void RefreshRows()
	{
		locatedMembers.clear();

		BuildRowsOnce();

		for (int pass = 1; blocksPending && liveMemory && pass < maximumBuildPasses; pass++)
		{
			liveMemory->Refresh();
			BuildRowsOnce();
		}
	}

	void DirtyRows()
	{
		liveRowsChanged = true;

		for (const auto* name : { "inspector_name", "inspector_class", "inspector_kind", "inspector_origin", "inspector_address" })
			State::Dirty(name);
	}

	bool SameRows(const std::vector<LiveRow>& first, const std::vector<LiveRow>& second)
	{
		const auto sameRow = [](const LiveRow& left, const LiveRow& right)
		{
			const auto sameField = [](const VectorField& leftField, const VectorField& rightField) { return leftField.key == rightField.key && leftField.value == rightField.value; };

			return left.key == right.key && left.type == right.type && left.expanded == right.expanded && left.value == right.value && left.valueKind == right.valueKind && left.detail == right.detail && left.realClass == right.realClass &&
				   left.label == right.label && left.options.size() == right.options.size() && left.selectWidth == right.selectWidth && left.filterable == right.filterable && left.filter == right.filter &&
				   std::ranges::equal(left.fields, right.fields, sameField);
		};

		return std::ranges::equal(first, second, sameRow);
	}

	void ShowVisibleLiveRows()
	{
		auto* document = Interface::GetDocument();
		auto* viewer = document ? document->GetElementById("live-viewer") : nullptr;

		const float pixelRatio = Interface::GetContext()->GetDensityIndependentPixelRatio();
		const bool hasViewport = viewer && viewer->GetClientHeight() > 0.0f;

		const float scrollTop = hasViewport ? viewer->GetScrollTop() / pixelRatio : 0.0f;
		const float viewHeight = hasViewport ? viewer->GetClientHeight() / pixelRatio : fallbackViewerHeight;
		const float overscan = liveOverscanRows * liveRowHeight;

		size_t first = liveRows.size();
		size_t last = liveRows.size();
		float heightAbove = 0.0f;
		float heightBelow = 0.0f;
		float position = 0.0f;

		for (size_t index = 0; index < liveRows.size(); index++)
		{
			const float height = liveRows[index].type == "super" ? superRowHeight : liveRowHeight;

			if (position + height <= scrollTop - overscan)
				heightAbove += height;
			else if (position >= scrollTop + viewHeight + overscan)
				heightBelow += height;
			else
			{
				first = std::min(first, index);
				last = index + 1;
			}

			position += height;
		}

		if (first > last)
			first = last;

		if (!liveRowsChanged && first == firstLiveRow && last == lastLiveRow)
			return;

		liveRowsChanged = false;
		firstLiveRow = first;
		lastLiveRow = last;

		visibleLiveRows.assign(liveRows.begin() + static_cast<std::ptrdiff_t>(first), liveRows.begin() + static_cast<std::ptrdiff_t>(last));
		liveTop = std::format("{}dp", heightAbove);
		liveBottom = std::format("{}dp", heightBelow);

		State::Dirty("live_rows");
		State::Dirty("live_top");
		State::Dirty("live_bottom");
	}

	void RefreshAll()
	{
		RefreshRows();
		RefreshInspectors();

		liveRowsChanged = true;

		State::Model().DirtyAllVariables();
	}

	void StopLive()
	{
		if (liveMemory)
			liveMemory->Stop();

		editingValue = false;
		rowsStale = false;
		liveRows.clear();
		editTargets.clear();
		heldBlocks.clear();
		usedBlocks.clear();
		liveMemory.reset();
		reader.reset();
		liveEngine = nullptr;
		structsByPath.clear();
		runtimeClassCache.clear();
		structEdgeCache.clear();
		foundPaths.clear();
		pathSearch = {};
		objectAddresses.clear();
		objectsRead = 0;
		objectEntries.clear();
		classInfos.clear();
		outerPaths.clear();
		matchingObjects.clear();
		objectViews.clear();
		pickedObject = 0;
	}

	Reflection::Struct* EdgeTarget(const Reflection::Member& member)
	{
		const auto* type = &member.type;

		if (type->kind == PropertyKind::ArrayProperty && type->subTypes.size() == 1)
			type = &type->subTypes[0];

		if (type->kind != PropertyKind::ObjectProperty && type->kind != PropertyKind::StructProperty)
			return nullptr;

		auto* target = FindStruct(type->name);
		if (!target || genericGraphTargets.contains(target->cppName))
			return nullptr;

		return target;
	}

	bool ReachesTarget(Reflection::Struct* structure, const Reflection::Struct* target)
	{
		const auto chain = SuperChain(structure);

		return std::ranges::find(chain, target) != chain.end();
	}

	Workspace::Member ViewMember(const Reflection::Member& member)
	{
		return {
			.offset = static_cast<uint32_t>(member.offset),
			.bit = member.isBit ? member.bitOffset : -1,
			.type = member.type.ToCpp(false),
			.name = member.name,
			.size = static_cast<uint32_t>(member.size),
			.missed = member.missed,
		};
	}

	void RefreshSearchResults()
	{
		constexpr size_t maximumGroups = 40;

		resultGroups.clear();

		const auto query = Rml::StringUtilities::ToLower(Rml::StringUtilities::StripWhitespace(searchQuery));

		if (!ActiveInspector() || query.empty())
			return;

		std::vector<ResultGroup> memberMatches;

		for (const auto& package : Session::Database().Packages())
		{
			for (const auto& structure : package.classes)
			{
				ResultGroup group{
					.structName = structure.cppName,
					.kind = "class",
					.selected = searchTargetStruct == structure.cppName && searchTargetMember.empty(),
				};

				for (const auto& member : structure.definedMembers)
				{
					if (member.missed || Rml::StringUtilities::ToLower(member.name).find(query) == std::string::npos)
						continue;

					const auto view = ViewMember(member);

					group.members.push_back({
						.name = member.name,
						.offset = "+" + Workspace::Hex(view.offset),
						.kind = Workspace::MemberKind(view),
						.type = view.type,
						.selected = searchTargetStruct == structure.cppName && searchTargetMember == member.name,
					});
				}

				if (Rml::StringUtilities::ToLower(structure.cppName).find(query) != std::string::npos)
					resultGroups.push_back(std::move(group));
				else if (!group.members.empty())
					memberMatches.push_back(std::move(group));

				if (resultGroups.size() >= maximumGroups)
					return;
			}
		}

		for (auto& group : memberMatches)
		{
			if (resultGroups.size() >= maximumGroups)
				return;

			resultGroups.push_back(std::move(group));
		}
	}

	bool IsPointerHop(const Reflection::Member& member)
	{
		const auto& type = member.type.kind == PropertyKind::ArrayProperty && member.type.subTypes.size() == 1 ? member.type.subTypes[0] : member.type;

		return type.kind == PropertyKind::ObjectProperty;
	}

	int SearchElementStride(const Reflection::FieldType& elementType)
	{
		if (elementType.kind != PropertyKind::StructProperty)
			return static_cast<int>(sizeof(uint64_t));

		return reader->GetLayout().TypeSize(elementType);
	}

	bool HasObjectEdges(Reflection::Struct* structure)
	{
		const auto [cached, inserted] = structEdgeCache.try_emplace(structure, false);
		if (!inserted)
			return cached->second;

		auto& hasEdges = cached->second;

		for (auto* owner : SuperChain(structure))
		{
			for (const auto& member : owner->definedMembers)
			{
				auto* edgeTarget = member.missed ? nullptr : EdgeTarget(member);
				if (!edgeTarget)
					continue;

				if (IsPointerHop(member) || HasObjectEdges(edgeTarget))
				{
					hasEdges = true;
					return true;
				}
			}
		}

		return false;
	}

	const Reflection::Member* SearchTargetMember()
	{
		const auto* targetStruct = FindStruct(searchTargetStruct);

		if (!targetStruct || searchTargetMember.empty())
			return nullptr;

		const auto found = std::ranges::find(targetStruct->definedMembers, searchTargetMember, &Reflection::Member::name);

		return found == targetStruct->definedMembers.end() ? nullptr : &*found;
	}

	void RefreshPaths()
	{
		pathViews.clear();

		const auto* inspector = ActiveInspector();
		if (!inspector || !searchHasPaths)
			return;

		const auto* targetMember = SearchTargetMember();

		for (size_t pathIndex = 0; pathIndex < foundPaths.size(); pathIndex++)
		{
			const auto& hops = foundPaths[pathIndex];

			PathView view{
				.title = std::format("Path {}", pathIndex + 1),
				.via = inspector->name,
				.levels = std::format("{}{} {}", hops.empty() ? "" : hops.back().target->cppName + " · ", hops.size(), hops.size() == 1 ? "level" : "levels"),
				.expanded = expandedPath == static_cast<int>(pathIndex),
			};

			for (const auto& hop : hops)
				view.via += " → " + hop.member->name + (hop.index >= 0 ? std::format("[{}]", hop.index) : "");

			if (targetMember)
				view.via += " → " + targetMember->name;

			for (size_t hopIndex = 0; hopIndex < hops.size(); hopIndex++)
			{
				const auto& hop = hops[hopIndex];

				view.hops.push_back({
					.depth = static_cast<int>(hopIndex) + 1,
					.tokens = Workspace::TypeTokens(hop.member->type.ToCpp(false)),
					.member = hop.member->name + (hop.index >= 0 ? std::format("[{}]", hop.index) : ""),
					.offset = "+" + Workspace::Hex(static_cast<uint64_t>(hop.member->offset)),
					.inspectable = IsPointerHop(*hop.member),
					.last = hopIndex + 1 == hops.size() && !targetMember,
				});
			}

			if (targetMember)
			{
				view.hops.push_back({
					.depth = static_cast<int>(hops.size()) + 1,
					.tokens = Workspace::TypeTokens(targetMember->type.ToCpp(false)),
					.member = targetMember->name,
					.offset = "+" + Workspace::Hex(static_cast<uint64_t>(targetMember->offset)),
					.inspectable = targetMember->type.kind == PropertyKind::ObjectProperty,
					.last = true,
				});
			}

			pathViews.push_back(std::move(view));
		}
	}

	Reflection::Struct* RuntimeStruct(const uint64_t objectAddress)
	{
		const auto className = RuntimeClassName(objectAddress);

		return className.empty() ? nullptr : FindStruct(className);
	}

	bool TargetMemberIsSet(const uint64_t objectAddress)
	{
		const auto* member = pathSearch.targetMember;

		if (!member || member->type.kind != PropertyKind::ObjectProperty)
			return true;

		return ReadMemberPointer(pathSearch.target, *member, objectAddress + static_cast<uint64_t>(member->offset)) != 0;
	}

	void QueueSearchChild(const SearchNode& parent, const Reflection::Member& member, const uint64_t childAddress, const int index)
	{
		if (childAddress < minimumUserAddress || childAddress > maximumUserAddress || childAddress == pathSearch.rootAddress)
			return;

		const auto* route = parent.hops.empty() ? &member : parent.hops.front().member;

		if (pathSearch.pathsByRoute[route] >= maximumPathsPerRoute)
			return;

		auto& visited = pathSearch.visitedByRoute[route];

		if (visited.contains(childAddress))
			return;

		auto* childStructure = RuntimeStruct(childAddress);
		if (!childStructure)
			return;

		pathSearch.checkedObjects++;

		if (!ReachesTarget(childStructure, pathSearch.target))
			visited.insert(childAddress);

		auto hops = parent.hops;
		hops.push_back({ &member, childStructure, index });

		pathSearch.queue.push_back({ childAddress, childStructure, std::move(hops) });
	}

	void QueueSearchStruct(const SearchNode& parent, const Reflection::Member& member, Reflection::Struct* structure, const uint64_t structAddress, const int index)
	{
		const auto* route = parent.hops.empty() ? &member : parent.hops.front().member;

		if (pathSearch.pathsByRoute[route] >= maximumPathsPerRoute)
			return;

		auto hops = parent.hops;
		hops.push_back({ &member, structure, index });

		pathSearch.queue.push_back({ structAddress, structure, std::move(hops) });
	}

	void ExpandSearchNode(const SearchNode& node)
	{
		const auto& process = liveEngine->GetProcess();
		const int blockSize = std::min(StructSize(*node.structure), maximumSearchBlock);

		if (blockSize <= 0)
			return;

		std::vector<std::byte> block(static_cast<size_t>(blockSize));

		if (!process.Read(node.address, block.data(), block.size()))
			return;

		const auto readBlock = [&block]<typename T>(const int offset, T& value)
		{
			if (offset < 0 || static_cast<size_t>(offset) + sizeof(T) > block.size())
				return false;

			std::memcpy(&value, block.data() + offset, sizeof(T));
			return true;
		};

		struct RankedMember
		{
			const Reflection::Member* member = nullptr;
			Reflection::Struct* edgeTarget = nullptr;
			bool isPointer = false;
			bool isArray = false;
			int closeness = -1;
		};

		const auto targetChain = SuperChain(pathSearch.target);
		std::vector<RankedMember> members;

		for (auto* owner : SuperChain(node.structure))
		{
			for (const auto& member : owner->definedMembers)
			{
				auto* edgeTarget = member.missed ? nullptr : EdgeTarget(member);
				if (!edgeTarget)
					continue;

				const bool isPointer = IsPointerHop(member);
				if (!isPointer && !HasObjectEdges(edgeTarget))
					continue;

				const auto inChain = std::ranges::find(targetChain, edgeTarget);
				const int closeness = !isPointer || inChain == targetChain.end() ? -1 : static_cast<int>(inChain - targetChain.begin());

				members.push_back({ &member, edgeTarget, isPointer, member.type.kind == PropertyKind::ArrayProperty, closeness });
			}
		}

		std::ranges::stable_sort(members, [](const RankedMember& left, const RankedMember& right) { return left.isArray != right.isArray ? !left.isArray : left.closeness > right.closeness; });

		for (const auto& ranked : members)
		{
			const auto& member = *ranked.member;

			if (!ranked.isArray && !ranked.isPointer)
			{
				QueueSearchStruct(node, member, ranked.edgeTarget, node.address + static_cast<uint64_t>(member.offset), -1);
				continue;
			}

			uint64_t pointer = 0;

			if (!readBlock(member.offset, pointer))
				continue;

			if (!ranked.isArray)
			{
				pointer = ReadMemberPointer(node.structure, member, node.address + static_cast<uint64_t>(member.offset));
				QueueSearchChild(node, member, pointer, -1);
				continue;
			}

			int32_t count = 0;

			if (!pointer || !readBlock(member.offset + 8, count) || count <= 0)
				continue;

			const auto elementCount = std::min(count, maximumSearchElements);

			if (!ranked.isPointer)
			{
				const auto stride = SearchElementStride(member.type.subTypes[0]);

				if (stride <= 0 || stride > Live::maxContainerElementSize || pointer < minimumUserAddress || pointer > maximumUserAddress)
					continue;

				for (int32_t index = 0; index < elementCount; index++)
					QueueSearchStruct(node, member, ranked.edgeTarget, pointer + static_cast<uint64_t>(index) * static_cast<uint64_t>(stride), index);

				continue;
			}

			std::vector<uint64_t> elements(static_cast<size_t>(elementCount));

			if (!process.Read(pointer, elements.data(), elements.size() * sizeof(uint64_t)))
				continue;

			for (size_t index = 0; index < elements.size(); index++)
				QueueSearchChild(node, member, elements[index], static_cast<int>(index));
		}
	}

	void FinishPathSearch()
	{
		searchStatus = std::format("Checked {} live objects", Workspace::FormatCount(static_cast<int64_t>(pathSearch.checkedObjects)));

		pathSearch.running = false;
		pathSearch.queue.clear();
		pathSearch.visitedByRoute.clear();
		pathSearch.pathsByRoute.clear();
		pathSearch.foundTargets.clear();
	}

	void StepPathSearch()
	{
		const auto deadline = Clock::now() + searchSliceTime;
		const size_t previousPathCount = foundPaths.size();

		while (!pathSearch.queue.empty() && foundPaths.size() < maximumFoundPaths && Clock::now() < deadline)
		{
			auto node = std::move(pathSearch.queue.front());
			pathSearch.queue.pop_front();

			if (!node.hops.empty() && ReachesTarget(node.structure, pathSearch.target))
			{
				const auto* route = node.hops.front().member;
				auto& routePaths = pathSearch.pathsByRoute[route];

				if (routePaths < maximumPathsPerRoute && TargetMemberIsSet(node.address) && pathSearch.foundTargets.emplace(route, node.address).second)
				{
					foundPaths.push_back(std::move(node.hops));
					routePaths++;
				}

				continue;
			}

			const bool routeFull = !node.hops.empty() && pathSearch.pathsByRoute[node.hops.front().member] >= maximumPathsPerRoute;

			if (node.hops.size() < maximumPathHops && !routeFull)
				ExpandSearchNode(node);
		}

		const bool finished = pathSearch.queue.empty() || foundPaths.size() >= maximumFoundPaths || pathSearch.checkedObjects >= maximumSearchObjects;

		if (finished)
			FinishPathSearch();
		else
			searchStatus = std::format("Searching live objects, {} checked", Workspace::FormatCount(static_cast<int64_t>(pathSearch.checkedObjects)));

		if (foundPaths.size() != previousPathCount)
		{
			RefreshPaths();
			State::Dirty("path_views");
		}

		State::Dirty("search_status");
		State::Dirty("path_search_running");
	}

	void StartPathSearch(const uint64_t rootAddress, Reflection::Struct* root, Reflection::Struct* target, const Reflection::Member* targetMember)
	{
		pathSearch = {};
		pathSearch.target = target;
		pathSearch.targetMember = targetMember;
		foundPaths.clear();

		if (ReachesTarget(root, target) && TargetMemberIsSet(rootAddress))
			foundPaths.emplace_back();

		pathSearch.rootAddress = rootAddress;
		pathSearch.queue.push_back({ rootAddress, root, {} });
		pathSearch.running = true;

		searchStatus = "Searching live objects";
	}

	uint64_t ResolveHopAddress(const std::vector<Hop>& hops, const size_t hopIndex)
	{
		const auto* inspector = ActiveInspector();
		if (!inspector || !liveEngine)
			return 0;

		const auto& process = liveEngine->GetProcess();
		auto address = inspector->address;

		for (size_t index = 0; index <= hopIndex && index < hops.size() && address; index++)
		{
			const auto& hop = hops[index];
			const auto& member = *hop.member;
			auto fieldAddress = address + static_cast<uint64_t>(member.offset);
			const auto* type = &member.type;

			if (type->kind == PropertyKind::ArrayProperty && type->subTypes.size() == 1)
			{
				const auto header = Live::ReadArrayHeader(process, fieldAddress);
				const int elementIndex = std::max(hop.index, 0);

				if (!header || header->count <= elementIndex)
					return 0;

				fieldAddress = header->data + static_cast<uint64_t>(elementIndex) * static_cast<uint64_t>(SearchElementStride(type->subTypes[0]));
				type = &type->subTypes[0];
			}

			auto* owner = index > 0 ? hops[index - 1].target : RuntimeStruct(inspector->address);

			if (!owner)
				owner = FindStruct(inspector->className);

			address = type->kind == PropertyKind::StructProperty ? fieldAddress : type == &member.type ? ReadMemberPointer(owner, member, fieldAddress) : process.Read<uint64_t>(fieldAddress);
		}

		return address;
	}

	void AddInspector(Inspector inspector)
	{
		inspector.id = "inspector" + std::to_string(++inspectorCounter);

		inspectors.push_back(std::move(inspector));
		activeIndex = static_cast<int>(inspectors.size()) - 1;

		State::CloseDialog();
		RefreshAll();
	}

	std::optional<uint64_t> ParseAddress(const Rml::String& text)
	{
		auto digits = Rml::StringUtilities::StripWhitespace(text);

		if (digits.starts_with("0x") || digits.starts_with("0X"))
			digits = digits.substr(2);

		uint64_t address = 0;
		const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), address, 16);

		if (digits.empty() || error != std::errc() || end != digits.data() + digits.size())
			return std::nullopt;

		return address;
	}

	Rml::String DescribeObject(const uint64_t address)
	{
		if (!address)
			return "nullptr";

		const auto className = RuntimeClassName(address);

		return className.empty() ? Rml::String("not a known UObject") : className + " · " + ObjectName(address);
	}

	void RefreshAddressPreview()
	{
		const auto address = ParseAddress(addAddress);

		addressObjectClass = address && liveEngine ? DescribeObject(*address) : Rml::String("—");
	}

	void RefreshOffsetPreview()
	{
		offsetLeadsTo = "—";
		offsetPointsTo = "—";
		offsetObjectClass = "—";
		offsetPointsLabel = "Pointer points to";

		if (addOffsetIndex < 0 || addOffsetIndex >= static_cast<int>(offsetChoices.size()) || !liveEngine)
			return;

		const auto& offset = offsetChoices[static_cast<size_t>(addOffsetIndex)];

		if (offset.name == worldMapOffset)
			offsetPointsLabel = "First World";

		if (!offset.location)
		{
			offsetLeadsTo = "couldn't resolve";
			return;
		}

		const auto pointer = OffsetTarget(offset.name, offset.location);

		offsetLeadsTo = Workspace::ShortHex(offset.location);
		offsetPointsTo = Workspace::ShortHex(pointer);
		offsetObjectClass = DescribeObject(pointer);
	}

	void OpenAddInspector(const Rml::String& tab, const Rml::String& address, const Rml::String& name)
	{
		if (!liveEngine)
		{
			State::ShowToast("Start the live editor first");
			return;
		}

		addTab = tab;
		addAddress = address;
		addName = name;
		addOffsetIndex = 0;
		addDisplayName.clear();
		addError.clear();

		offsetOptions.clear();
		offsetChoices.clear();

		for (const auto& offset : Session::Config().offsets)
		{
			offsetOptions.push_back({ offset.name, std::to_string(offsetChoices.size()) });
			offsetChoices.push_back({ offset.name, Engine::ResolveOffset(liveEngine->GetProcess(), offset).value_or(0) });
		}

		RefreshAddressPreview();
		RefreshOffsetPreview();

		State::OpenDialog("add-inspector");
		State::Model().DirtyAllVariables();
	}

	void ShowAddError(const Rml::String& message)
	{
		addError = message;
		State::Dirty("add_error");
	}

	bool ReadingObjects()
	{
		return objectsRead < objectAddresses.size();
	}

	std::vector<std::string> FilterTerms(const std::string& filter)
	{
		std::vector<std::string> terms;

		for (const auto term : std::views::split(std::string_view(filter), ' '))
		{
			if (!std::ranges::empty(term))
				terms.emplace_back(std::ranges::begin(term), std::ranges::end(term));
		}

		return terms;
	}

	bool MatchesClass(const ClassInfo& classInfo, const std::string& classFilter)
	{
		if (classFilter.empty())
			return true;

		const bool hasPrefix = classFilter.size() > 1 && (classFilter.front() == 'u' || classFilter.front() == 'a');
		const auto unprefixed = hasPrefix ? std::string_view(classFilter).substr(1) : std::string_view();

		return std::ranges::any_of(classInfo.lowercaseChain, [&](const std::string& className) { return className == classFilter || className == unprefixed; });
	}

	bool MatchesFilter(const ObjectEntry& entry, const std::vector<std::string>& terms, const std::string& classFilter)
	{
		if (!MatchesClass(*entry.classInfo, classFilter))
			return false;

		return std::ranges::all_of(terms, [&entry](const std::string& term) { return entry.lowercaseName.find(term) != std::string::npos; });
	}

	const ClassInfo& ClassInfoOf(const UClass& objectClass)
	{
		const auto [cached, inserted] = classInfos.try_emplace(objectClass.Address());
		if (!inserted)
			return cached->second;

		auto& classInfo = cached->second;

		UStruct current = objectClass;

		for (int depth = 0; current && depth < maximumSuperDepth; depth++)
		{
			const auto className = current.NameString();

			if (depth == 0)
				classInfo.name = className;

			if (EngineName::Equals(className, "Field") || EngineName::Equals(className, "Package"))
				classInfo.holdsInstances = false;

			classInfo.lowercaseChain.push_back(TextHelpers::Lowercase(className));

			current = current.Super();
		}

		return classInfo;
	}

	const std::string& OuterPath(const UObject& outer)
	{
		std::vector<UObject> unknown;
		UObject current = outer;

		while (current && unknown.size() < maximumOuterDepth && !outerPaths.contains(current.Address()))
		{
			unknown.push_back(current);
			current = current.Outer();
		}

		const auto known = current ? outerPaths.find(current.Address()) : outerPaths.end();
		std::string path = known != outerPaths.end() ? known->second : std::string();

		for (auto pending = unknown.rbegin(); pending != unknown.rend(); ++pending)
		{
			if (!path.empty())
				path += '.';

			path += pending->NameString();
			outerPaths.emplace(pending->Address(), path);
		}

		return outerPaths.at(outer.Address());
	}

	void UpdateObjectStatus()
	{
		if (ReadingObjects())
		{
			objectStatus = std::format("Reading the object array: {} of {}", Workspace::FormatCount(static_cast<int64_t>(objectsRead)), Workspace::FormatCount(static_cast<int64_t>(objectAddresses.size())));
		}
		else
		{
			objectStatus = std::format("{} of {} live objects", Workspace::FormatCount(static_cast<int64_t>(matchingObjects.size())), Workspace::FormatCount(static_cast<int64_t>(objectEntries.size())));
		}

		State::Dirty("object_status");
	}

	void SetPickedObject(const uint64_t address)
	{
		pickedObject = address;
		pickedObjectClass = address ? DescribeObject(address) : Rml::String("—");
		objectRowsChanged = true;

		State::Dirty("picked_object_class");
		State::Dirty("can_add_inspector");
	}

	void StartReadingObjects()
	{
		liveEngine->RefreshObjects();

		objectAddresses = liveEngine->Objects().ReadAllObjectAddresses();
		std::erase(objectAddresses, uint64_t{ 0 });

		objectsRead = 0;
		objectEntries.clear();
		objectEntries.reserve(objectAddresses.size());
		classInfos.clear();
		outerPaths.clear();
		matchingObjects.clear();
		appliedFilter = TextHelpers::Lowercase(objectFilter);
		appliedClassFilter = TextHelpers::Lowercase(Rml::StringUtilities::StripWhitespace(objectClassFilter));
		filterDueTime.reset();

		SetPickedObject(0);
		UpdateObjectStatus();

		Logger::Log(LogLevel::Info, "LIVE", "Reading %zu objects from the object array", objectAddresses.size());
	}

	void ReadObjectsBatch()
	{
		const auto deadline = Clock::now() + objectReadBudget;
		const auto terms = FilterTerms(appliedFilter);
		const EngineSnapshot snapshot(*liveEngine);

		while (ReadingObjects() && Clock::now() < deadline)
		{
			for (int step = 0; step < objectsPerClockCheck && ReadingObjects(); step++)
			{
				const UObject object(liveEngine, objectAddresses[objectsRead++]);

				const auto objectClass = object.Class();
				if (!objectClass)
					continue;

				const auto& classInfo = ClassInfoOf(objectClass);
				if (!classInfo.holdsInstances)
					continue;

				const auto objectName = object.NameString();
				if (EngineName::StartsWith(objectName, "Default__"))
					continue;

				std::string fullName = classInfo.name + ' ';

				if (const auto outer = object.Outer())
					fullName += OuterPath(outer) + '.';

				fullName += objectName;

				auto lowercaseName = TextHelpers::Lowercase(fullName);

				objectEntries.push_back({ object.Address(), std::move(fullName), std::move(lowercaseName), &classInfo });

				if (MatchesFilter(objectEntries.back(), terms, appliedClassFilter))
					matchingObjects.push_back(objectEntries.size() - 1);
			}
		}

		objectRowsChanged = true;
		UpdateObjectStatus();
	}

	void FilterObjects()
	{
		auto filter = TextHelpers::Lowercase(objectFilter);
		auto classFilter = TextHelpers::Lowercase(Rml::StringUtilities::StripWhitespace(objectClassFilter));
		const auto terms = FilterTerms(filter);

		const bool narrowsPrevious = classFilter == appliedClassFilter && filter.starts_with(appliedFilter);

		appliedFilter = std::move(filter);
		appliedClassFilter = std::move(classFilter);

		if (narrowsPrevious)
		{
			std::erase_if(matchingObjects, [&terms](const size_t index) { return !MatchesFilter(objectEntries[index], terms, appliedClassFilter); });
		}
		else
		{
			matchingObjects.clear();

			for (size_t index = 0; index < objectEntries.size(); index++)
			{
				if (MatchesFilter(objectEntries[index], terms, appliedClassFilter))
					matchingObjects.push_back(index);
			}
		}

		objectRowsChanged = true;
		UpdateObjectStatus();
	}

	void PickObject(const int matchIndex)
	{
		if (matchIndex < 0 || matchIndex >= static_cast<int>(matchingObjects.size()))
			return;

		SetPickedObject(objectEntries[matchingObjects[static_cast<size_t>(matchIndex)]].address);
	}

	void AddObjectInspector(const uint64_t address)
	{
		auto className = RuntimeClassName(address);

		if (className.empty())
		{
			ShowAddError(Workspace::ShortHex(address) + " doesn't point to a UObject the SDK knows.");
			return;
		}

		const auto name = Rml::StringUtilities::StripWhitespace(addName);

		Logger::Log(LogLevel::Info, "LIVE", "Added inspector for %s at 0x%llX", className.c_str(), static_cast<unsigned long long>(address));

		AddInspector({ .name = name.empty() ? ObjectName(address) : name, .className = std::move(className), .address = address });
	}

	void ConfirmInspector()
	{
		if (!liveEngine)
			return;

		if (addTab == "address")
		{
			const auto address = ParseAddress(addAddress);

			if (!address)
			{
				ShowAddError("Only hexadecimal characters are supported.");
				return;
			}

			AddObjectInspector(*address);
			return;
		}

		if (addTab == "objects")
		{
			if (pickedObject)
				AddObjectInspector(pickedObject);

			return;
		}

		if (addOffsetIndex < 0 || addOffsetIndex >= static_cast<int>(offsetChoices.size()))
			return;

		const auto& offset = offsetChoices[static_cast<size_t>(addOffsetIndex)];

		if (!offset.location)
		{
			ShowAddError(offset.name + " couldn't be resolved.");
			return;
		}

		const auto pointer = OffsetTarget(offset.name, offset.location);
		auto className = RuntimeClassName(pointer);

		if (className.empty())
		{
			ShowAddError(offset.name == worldMapOffset ? offset.name + " doesn't hold any Worlds." : offset.name + " doesn't lead to a pointer to a UObject.");
			return;
		}

		const auto name = Rml::StringUtilities::StripWhitespace(addDisplayName);

		Logger::Log(LogLevel::Info, "LIVE", "Added inspector for %s through %s", className.c_str(), offset.name.c_str());

		AddInspector({
			.name = name.empty() ? offset.name : name,
			.className = std::move(className),
			.address = pointer,
			.origin = offset.name == worldMapOffset ? offset.name + "[World]" : offset.name + "->",
			.offsetName = offset.name,
			.pointerLocation = offset.location,
		});
	}

	void OpenSearch()
	{
		const auto* inspector = ActiveInspector();
		auto* root = inspector ? FindStruct(inspector->className) : nullptr;

		if (!root)
			return;

		searchQuery.clear();
		searchTargetStruct.clear();
		searchTargetMember.clear();
		searchHasPaths = false;
		expandedPath = 0;
		foundPaths.clear();
		pathSearch = {};
		searchStatus.clear();

		RefreshSearchResults();
		RefreshPaths();

		State::OpenDialog("live-search");
		State::Model().DirtyAllVariables();
	}

	void PickTarget(const Rml::String& structName, const Rml::String& memberName)
	{
		const auto* inspector = ActiveInspector();
		if (!inspector || !inspector->address || !liveEngine)
			return;

		auto* root = RuntimeStruct(inspector->address);
		auto* target = FindStruct(structName);

		if (!root)
			root = FindStruct(inspector->className);

		if (!root || !target)
			return;

		const Reflection::Member* targetMember = nullptr;

		if (!memberName.empty())
		{
			const auto found = std::ranges::find(target->definedMembers, memberName, &Reflection::Member::name);

			if (found != target->definedMembers.end())
				targetMember = &*found;
		}

		searchTargetStruct = structName;
		searchTargetMember = memberName;
		expandedPath = 0;
		searchHasPaths = true;

		StartPathSearch(inspector->address, root, target, targetMember);

		RefreshSearchResults();
		RefreshPaths();
		State::Model().DirtyAllVariables();
	}

	void InspectHop(const int pathIndex, const int hopIndex)
	{
		if (pathIndex < 0 || pathIndex >= static_cast<int>(foundPaths.size()))
			return;

		const auto& hops = foundPaths[static_cast<size_t>(pathIndex)];
		const auto* targetMember = SearchTargetMember();
		const bool inspectsTarget = targetMember && hopIndex == static_cast<int>(hops.size());

		if (hopIndex < 0 || (hopIndex >= static_cast<int>(hops.size()) && !inspectsTarget))
			return;

		uint64_t address = 0;
		std::string memberName;

		if (inspectsTarget)
		{
			const auto* inspector = ActiveInspector();
			const auto ownerAddress = hops.empty() ? (inspector ? inspector->address : 0) : ResolveHopAddress(hops, hops.size() - 1);

			address = ownerAddress && liveEngine ? ReadMemberPointer(FindStruct(searchTargetStruct), *targetMember, ownerAddress + static_cast<uint64_t>(targetMember->offset)) : 0;
			memberName = targetMember->name;
		}
		else
		{
			address = ResolveHopAddress(hops, static_cast<size_t>(hopIndex));
			memberName = hops[static_cast<size_t>(hopIndex)].member->name;
		}

		if (!address)
		{
			State::ShowToast(memberName + " is null right now");
			return;
		}

		OpenAddInspector("address", Workspace::ShortHex(address), memberName);
	}

	void ToggleKey(const std::string& key)
	{
		if (key.ends_with(":more"))
		{
			const auto containerKey = key.substr(0, key.size() - 5);
			containerLimits[containerKey] = ContainerLimit(containerKey) + moreContainerElements;
		}
		else if (!expanded.erase(key))
			expanded.insert(key);

		RefreshRows();
		liveRowsChanged = true;
	}

	const EditTarget* FindEditTarget(const std::string& key, const PropertyKind kind, const std::string& requestedValue)
	{
		const auto found = editTargets.find(key);
		if (found == editTargets.end() || found->second.shownValue == requestedValue)
			return nullptr;

		const bool isBool = found->second.kind == PropertyKind::BoolProperty;
		const bool isEnum = found->second.kind == PropertyKind::EnumProperty;

		if (kind == PropertyKind::BoolProperty ? !isBool : kind == PropertyKind::EnumProperty ? !isEnum : isBool || isEnum)
			return nullptr;

		return &found->second;
	}

	void ApplyEdit(const bool written)
	{
		if (!written)
			return;

		RefreshRows();
		liveRowsChanged = true;
	}

	void LiveAction(Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments)
	{
		const auto action = WindowHelpers::ArgumentString(arguments, 0);

		if (action == "toggle")
			ToggleKey(WindowHelpers::ArgumentString(arguments, 1));
		else if (action == "filter_container")
		{
			const auto key = WindowHelpers::ArgumentString(arguments, 1);
			const auto filter = Rml::StringUtilities::StripWhitespace(WindowHelpers::ArgumentString(arguments, 2));

			if (filter.empty())
				containerFilters.erase(key);
			else
				containerFilters[key] = filter;

			containerLimits.erase(key);

			RefreshRows();
			liveRowsChanged = true;
		}
		else if (action == "select_inspector")
		{
			activeIndex = WindowHelpers::ArgumentInt(arguments, 1);
			RefreshAll();
		}
		else if (action == "remove_inspector")
		{
			event.StopPropagation();

			const int index = WindowHelpers::ArgumentInt(arguments, 1);
			if (index < 0 || index >= static_cast<int>(inspectors.size()))
				return;

			inspectors.erase(inspectors.begin() + index);
			activeIndex = std::min(activeIndex, static_cast<int>(inspectors.size()) - 1);

			RefreshAll();
		}
		else if (action == "open_in_sdk")
		{
			const auto className = inspectorClass;

			State::SetScreen("editor");
			EditorWindow::OpenObject(className);
		}
		else if (action == "set_value")
		{
			const bool committed = arguments.size() > 3 && arguments[3].Get<bool>();
			const auto text = Rml::StringUtilities::StripWhitespace(WindowHelpers::ArgumentString(arguments, 2));

			if (!committed)
				return;

			if (const auto* target = FindEditTarget(WindowHelpers::ArgumentString(arguments, 1), PropertyKind::Unknown, text))
				ApplyEdit(WriteNumber(*target, text));
		}
		else if (action == "set_bool")
		{
			const bool checked = !WindowHelpers::ArgumentString(arguments, 2).empty();

			if (const auto* target = FindEditTarget(WindowHelpers::ArgumentString(arguments, 1), PropertyKind::BoolProperty, checked ? "true" : "false"))
				ApplyEdit(WriteBool(*target, checked));
		}
		else if (action == "set_enum")
		{
			const auto value = WindowHelpers::ArgumentString(arguments, 2);

			if (const auto* target = FindEditTarget(WindowHelpers::ArgumentString(arguments, 1), PropertyKind::EnumProperty, value))
				ApplyEdit(WriteEnum(*target, value));
		}
		else if (action == "add_inspector")
			OpenAddInspector("address", {}, {});
		else if (action == "inspector_tab")
		{
			addTab = WindowHelpers::ArgumentString(arguments, 1);
			addError.clear();

			if (addTab == "objects" && objectEntries.empty() && !ReadingObjects() && liveEngine)
				StartReadingObjects();

			State::Dirty("add_tab");
			State::Dirty("add_error");
		}
		else if (action == "reload_objects" && liveEngine)
			StartReadingObjects();
		else if (action == "pick_object")
			PickObject(WindowHelpers::ArgumentInt(arguments, 1));
		else if (action == "add_object")
		{
			PickObject(WindowHelpers::ArgumentInt(arguments, 1));
			ConfirmInspector();
		}
		else if (action == "confirm_inspector")
			ConfirmInspector();
		else if (action == "open_search")
			OpenSearch();
		else if (action == "pick_target")
			PickTarget(WindowHelpers::ArgumentString(arguments, 1), WindowHelpers::ArgumentString(arguments, 2));
		else if (action == "toggle_path")
		{
			const int index = WindowHelpers::ArgumentInt(arguments, 1);

			expandedPath = expandedPath == index ? -1 : index;

			RefreshPaths();
			State::Dirty("path_views");
		}
		else if (action == "inspect_hop")
			InspectHop(WindowHelpers::ArgumentInt(arguments, 1), WindowHelpers::ArgumentInt(arguments, 2));
		else if (action == "editing")
			editingValue = arguments.size() > 1 && arguments[1].Get<bool>();
	}

	void RegisterTypes(Rml::DataModelConstructor& constructor)
	{
		if (auto handle = constructor.RegisterStruct<InspectorView>())
		{
			handle.RegisterMember("name", &InspectorView::name);
			handle.RegisterMember("sub", &InspectorView::sub);
			handle.RegisterMember("selected", &InspectorView::selected);
		}

		if (auto handle = constructor.RegisterStruct<ObjectView>())
		{
			handle.RegisterMember("name", &ObjectView::name);
			handle.RegisterMember("address", &ObjectView::address);
			handle.RegisterMember("index", &ObjectView::index);
			handle.RegisterMember("selected", &ObjectView::selected);
		}

		constructor.RegisterArray<std::vector<ObjectView>>();

		if (auto handle = constructor.RegisterStruct<OptionView>())
		{
			handle.RegisterMember("name", &OptionView::name);
			handle.RegisterMember("value", &OptionView::value);
		}

		if (auto handle = constructor.RegisterStruct<VectorField>())
		{
			handle.RegisterMember("label", &VectorField::label);
			handle.RegisterMember("key", &VectorField::key);
			handle.RegisterMember("value", &VectorField::value);
		}

		constructor.RegisterArray<std::vector<OptionView>>();
		constructor.RegisterArray<std::vector<VectorField>>();

		if (auto handle = constructor.RegisterStruct<LiveRow>())
		{
			handle.RegisterMember("type", &LiveRow::type);
			handle.RegisterMember("key", &LiveRow::key);
			handle.RegisterMember("indent", &LiveRow::indent);
			handle.RegisterMember("offset", &LiveRow::offset);
			handle.RegisterMember("has_twisty", &LiveRow::hasTwisty);
			handle.RegisterMember("expanded", &LiveRow::expanded);
			handle.RegisterMember("tokens", &LiveRow::tokens);
			handle.RegisterMember("real_class", &LiveRow::realClass);
			handle.RegisterMember("bit_suffix", &LiveRow::bitSuffix);
			handle.RegisterMember("name", &LiveRow::name);
			handle.RegisterMember("name_faint", &LiveRow::nameFaint);
			handle.RegisterMember("label", &LiveRow::label);
			handle.RegisterMember("summary", &LiveRow::summary);
			handle.RegisterMember("value_kind", &LiveRow::valueKind);
			handle.RegisterMember("value", &LiveRow::value);
			handle.RegisterMember("detail", &LiveRow::detail);
			handle.RegisterMember("options", &LiveRow::options);
			handle.RegisterMember("select_width", &LiveRow::selectWidth);
			handle.RegisterMember("fields", &LiveRow::fields);
			handle.RegisterMember("color", &LiveRow::color);
			handle.RegisterMember("filterable", &LiveRow::filterable);
			handle.RegisterMember("filter", &LiveRow::filter);
		}

		if (auto handle = constructor.RegisterStruct<ResultMember>())
		{
			handle.RegisterMember("name", &ResultMember::name);
			handle.RegisterMember("offset", &ResultMember::offset);
			handle.RegisterMember("kind", &ResultMember::kind);
			handle.RegisterMember("type", &ResultMember::type);
			handle.RegisterMember("selected", &ResultMember::selected);
		}

		constructor.RegisterArray<std::vector<ResultMember>>();

		if (auto handle = constructor.RegisterStruct<ResultGroup>())
		{
			handle.RegisterMember("struct_name", &ResultGroup::structName);
			handle.RegisterMember("kind", &ResultGroup::kind);
			handle.RegisterMember("selected", &ResultGroup::selected);
			handle.RegisterMember("members", &ResultGroup::members);
		}

		if (auto handle = constructor.RegisterStruct<HopView>())
		{
			handle.RegisterMember("depth", &HopView::depth);
			handle.RegisterMember("tokens", &HopView::tokens);
			handle.RegisterMember("member", &HopView::member);
			handle.RegisterMember("offset", &HopView::offset);
			handle.RegisterMember("inspectable", &HopView::inspectable);
			handle.RegisterMember("last", &HopView::last);
		}

		constructor.RegisterArray<std::vector<HopView>>();

		if (auto handle = constructor.RegisterStruct<PathView>())
		{
			handle.RegisterMember("title", &PathView::title);
			handle.RegisterMember("via", &PathView::via);
			handle.RegisterMember("levels", &PathView::levels);
			handle.RegisterMember("expanded", &PathView::expanded);
			handle.RegisterMember("hops", &PathView::hops);
		}

		constructor.RegisterArray<std::vector<InspectorView>>();
		constructor.RegisterArray<std::vector<LiveRow>>();
		constructor.RegisterArray<std::vector<ResultGroup>>();
		constructor.RegisterArray<std::vector<PathView>>();
	}
}

void LiveWindow::Bind(Rml::DataModelConstructor& constructor)
{
	RegisterTypes(constructor);

	constructor.Bind("inspectors", &inspectorViews);
	constructor.Bind("live_rows", &visibleLiveRows);
	constructor.Bind("type_column_flex", &typeColumnFlex);
	constructor.Bind("name_column_flex", &nameColumnFlex);
	constructor.Bind("live_top", &liveTop);
	constructor.Bind("live_bottom", &liveBottom);
	constructor.Bind("guess_super_class", &guessSuperClass);
	constructor.BindFunc("has_inspector", [](Rml::Variant& value) { value = ActiveInspector() != nullptr; });
	constructor.BindFunc("inspector_count", [](Rml::Variant& value) { value = static_cast<int>(inspectors.size()); });
	constructor.Bind("inspector_name", &inspectorName);
	constructor.Bind("inspector_class", &inspectorClass);
	constructor.Bind("inspector_kind", &inspectorKind);
	constructor.Bind("inspector_origin", &inspectorOrigin);
	constructor.Bind("inspector_address", &inspectorAddress);

	constructor.Bind("add_tab", &addTab);
	constructor.Bind("add_address", &addAddress);
	constructor.Bind("add_name", &addName);
	constructor.Bind("add_offset_index", &addOffsetIndex);
	constructor.Bind("add_display_name", &addDisplayName);
	constructor.Bind("add_error", &addError);
	constructor.Bind("offset_options", &offsetOptions);
	constructor.Bind("offset_leads_to", &offsetLeadsTo);
	constructor.Bind("offset_points_to", &offsetPointsTo);
	constructor.Bind("offset_points_label", &offsetPointsLabel);
	constructor.Bind("offset_object_class", &offsetObjectClass);
	constructor.Bind("address_object_class", &addressObjectClass);
	constructor.BindFunc("can_add_inspector", [](Rml::Variant& value)
	{
		if (addTab == "address")
			value = !Rml::StringUtilities::StripWhitespace(addAddress).empty();
		else if (addTab == "objects")
			value = pickedObject != 0;
		else
			value = !offsetChoices.empty();
	});

	constructor.Bind("object_filter", &objectFilter);
	constructor.Bind("object_class_filter", &objectClassFilter);
	constructor.Bind("object_status", &objectStatus);
	constructor.Bind("object_rows", &objectViews);
	constructor.Bind("picked_object_class", &pickedObjectClass);
	objectList.Bind(constructor, "object_top", "object_bottom");

	constructor.Bind("search_query", &searchQuery);
	constructor.Bind("result_groups", &resultGroups);
	constructor.Bind("search_has_paths", &searchHasPaths);
	constructor.Bind("search_status", &searchStatus);
	constructor.BindFunc("path_search_running", [](Rml::Variant& value) { value = pathSearch.running; });
	constructor.Bind("search_target", &searchTargetStruct);
	constructor.Bind("path_views", &pathViews);

	constructor.BindEventCallback("live", &LiveAction);
}

void LiveWindow::Update(Rml::DataModelHandle model)
{
	if (model.IsVariableDirty("search_query"))
	{
		RefreshSearchResults();
		model.DirtyVariable("result_groups");
	}

	if (model.IsVariableDirty("add_offset_index"))
	{
		RefreshOffsetPreview();
		model.DirtyVariable("offset_leads_to");
		model.DirtyVariable("offset_points_to");
		model.DirtyVariable("offset_points_label");
		model.DirtyVariable("offset_object_class");
	}

	if (model.IsVariableDirty("add_address"))
	{
		RefreshAddressPreview();
		model.DirtyVariable("address_object_class");
	}

	if (model.IsVariableDirty("add_address") || model.IsVariableDirty("add_tab"))
		model.DirtyVariable("can_add_inspector");

	if (liveEngine && ReadingObjects())
		ReadObjectsBatch();

	if (model.IsVariableDirty("object_filter") || model.IsVariableDirty("object_class_filter"))
		filterDueTime = Clock::now() + filterDelay;

	if (filterDueTime && Clock::now() >= *filterDueTime)
	{
		filterDueTime.reset();
		FilterObjects();
	}

	if (State::dialog == "add-inspector" && addTab == "objects" && (objectList.Update(matchingObjects.size()) || objectRowsChanged))
	{
		objectViews.clear();

		for (auto matchIndex = objectList.First(); matchIndex < objectList.Last(); matchIndex++)
		{
			const auto& entry = objectEntries[matchingObjects[matchIndex]];

			objectViews.push_back({ entry.fullName, Workspace::ShortHex(entry.address), static_cast<int>(matchIndex), entry.address == pickedObject });
		}

		objectRowsChanged = false;
		model.DirtyVariable("object_rows");
	}

	if (!editingValue)
		ShowVisibleLiveRows();

	if (!liveMemory)
		return;

	if (Session::GetEngine() != liveEngine)
	{
		Logger::Log(LogLevel::Warning, "LIVE", "The engine went away, stopping the live editor");
		StopLive();
		RefreshAll();
		return;
	}

	if (pathSearch.running)
	{
		if (State::dialog == "live-search")
			StepPathSearch();
		else
			FinishPathSearch();
	}

	if (State::screen != "live" || !ActiveInspector())
		return;

	const auto now = Clock::now();

	if (now < nextTickTime)
		return;

	nextTickTime = now + tickInterval;

	const auto* inspector = ActiveInspector();
	const auto previousAddress = inspector->address;

	const auto previousRows = std::move(liveRows);

	locatedMembers.clear();
	BuildRowsOnce();

	rowsStale = rowsStale || !SameRows(previousRows, liveRows);

	if (rowsStale && !editingValue)
	{
		rowsStale = false;
		DirtyRows();
	}

	if (inspector->address != previousAddress)
	{
		RefreshInspectors();
		State::Dirty("inspectors");
	}
}

void LiveWindow::ResizeColumn(Rml::DataModelHandle model, const Rml::String& handleId, const float mouseX)
{
	const bool resizesType = handleId == "live-resize-type";

	auto* document = Interface::GetDocument();
	auto* headerCell = document ? document->GetElementById(resizesType ? "live-head-type" : "live-head-name") : nullptr;

	if (!headerCell)
		return;

	const float pixelRatio = Interface::GetContext()->GetDensityIndependentPixelRatio();
	const float horizontalPadding = headerCell->GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Left) + headerCell->GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Right);

	const float requestedWidth = (mouseX - headerCell->GetAbsoluteLeft() - horizontalPadding) / pixelRatio;
	const auto flex = std::format("0 0 {}dp", static_cast<int>(std::clamp(requestedWidth, minimumColumnWidth, maximumColumnWidth)));

	auto& columnFlex = resizesType ? typeColumnFlex : nameColumnFlex;

	if (columnFlex == flex)
		return;

	columnFlex = flex;
	model.DirtyVariable(resizesType ? "type_column_flex" : "name_column_flex");
}

bool LiveWindow::Start()
{
	auto* engine = Session::GetEngine();

	if (!engine)
	{
		State::ShowToast("The live editor needs an attached game");
		return false;
	}

	if (engine != liveEngine)
	{
		StopLive();

		reader = std::make_unique<Live::ValueReader>(*engine, Session::Database());
		liveMemory = std::make_unique<Live::LiveMemory>(engine->GetProcess());
		liveEngine = engine;

		IndexStructs();
	}

	liveMemory->Start();
	RefreshAll();

	return true;
}

void LiveWindow::Stop()
{
	StopLive();
	RefreshAll();
}

void LiveWindow::ToggleGuessClass()
{
	guessSuperClass = !guessSuperClass;

	RefreshAll();
}

void LiveWindow::ClearClassCache()
{
	runtimeClassCache.clear();

	Logger::Log(LogLevel::Info, "LIVE", "Cleared superclass cache!");

	RefreshAll();
}
