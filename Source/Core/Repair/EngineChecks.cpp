#include "Core/Repair/EngineChecks.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Detection/ObjectArrayDetection.hpp"
#include "Core/Objects/UClass.hpp"
#include "Core/Objects/UFunction.hpp"
#include "Core/Objects/UObject.hpp"
#include "Core/Objects/UStruct.hpp"
#include "Core/Properties/Property.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <set>
#include <unordered_set>

namespace
{
	using State = EngineCheck::State;

	constexpr size_t sampleSize = 2000;
	constexpr size_t minimumObjectCount = 100;
	constexpr size_t maximumEvidence = 6;
	constexpr size_t maximumNameLength = 1024;
	constexpr int maximumOuterDepth = 64;
	constexpr size_t rawWordCount = 16;
	constexpr size_t rawWordsPerLine = 4;
	constexpr double requiredObjectShare = 0.5;
	constexpr double requiredShare = 0.8;
	constexpr std::string_view corePackagePath = "/Script/CoreUObject";

	struct KnownStruct
	{
		std::string_view name;
		std::vector<std::string_view> members;
	};

	const std::vector<KnownStruct>& KnownStructs()
	{
		static const std::vector<KnownStruct> structs{
			{ "Vector", { "X", "Y", "Z" } },
			{ "Color", { "B", "G", "R", "A" } },
			{ "Guid", { "A", "B", "C", "D" } },
			{ "LinearColor", { "R", "G", "B", "A" } },
			{ "Rotator", { "Pitch", "Yaw", "Roll" } },
		};

		return structs;
	}

	std::string Printable(const std::string& text)
	{
		std::string printable;

		for (const char character : text.substr(0, 60))
		{
			const auto byte = static_cast<unsigned char>(character);
			printable += byte < 0x20 || byte == 0x7F ? std::format("\\x{:02X}", byte) : std::string(1, character);
		}

		return printable;
	}

	bool IsReadable(const std::string& name)
	{
		const bool hasLetter = std::ranges::any_of(
			name, [](const char character) { return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') || static_cast<unsigned char>(character) >= 0x80; });
		const bool hasControlCharacter = std::ranges::any_of(name, [](const char character) { return static_cast<unsigned char>(character) < 0x20 || character == 0x7F; });

		return hasLetter && !hasControlCharacter && name.size() <= maximumNameLength;
	}

	bool IsValidUtf8(const std::string& text)
	{
		for (size_t position = 0; position < text.size();)
		{
			const auto byte = static_cast<unsigned char>(text[position]);
			const size_t length = byte < 0x80 ? 1 : (byte & 0xE0) == 0xC0 ? 2 : (byte & 0xF0) == 0xE0 ? 3 : (byte & 0xF8) == 0xF0 ? 4 : 0;

			if (length == 0 || position + length > text.size())
				return false;

			for (size_t offset = 1; offset < length; offset++)
			{
				if ((static_cast<unsigned char>(text[position + offset]) & 0xC0) != 0x80)
					return false;
			}

			position += length;
		}

		return true;
	}

	double Share(const size_t part, const size_t total)
	{
		return total == 0 ? 0.0 : static_cast<double>(part) / static_cast<double>(total);
	}

	class Runner
	{
	public:
		Runner(Engine& engine, const DumpProgress* progress) : engine(engine), progress(progress) {}

		std::vector<EngineCheck> Run()
		{
			const EngineSnapshot snapshot(engine);

			using Step = EngineCheck (Runner::*)();

			const std::array<std::pair<const char*, Step>, 7> steps{ {
				{ "Object list", &Runner::CheckObjects },
				{ "Object classes", &Runner::CheckClasses },
				{ "Object names", &Runner::CheckNames },
				{ "Object outers", &Runner::CheckOuters },
				{ "Class hierarchy", &Runner::CheckHierarchy },
				{ "Struct members", &Runner::CheckStructs },
				{ "Functions", &Runner::CheckFunctions },
			} };

			std::vector<EngineCheck> checks;
			bool hasFailed = false;

			for (const auto& [name, step] : steps)
			{
				if (hasFailed || (progress && progress->IsCancelled()))
				{
					checks.push_back({ .name = name, .summary = "Not checked, an earlier check has to pass first." });
					continue;
				}

				auto check = (this->*step)();
				check.name = name;
				hasFailed = check.state == State::Failed;

				if (hasFailed)
					AddRawData(check);

				checks.push_back(std::move(check));
			}

			return checks;
		}

	private:
		[[nodiscard]] static EngineCheck Judge(const size_t good, const size_t total, const double required, std::string summary)
		{
			return { .state = Share(good, total) >= required ? State::Passed : State::Failed, .summary = std::move(summary) };
		}

		[[nodiscard]] std::string RawPointer(const uint64_t object, const int& offset) const
		{
			if (offset < 0)
				return "the member wasn't found";

			const auto raw = engine.GetProcess().Read<uint64_t>(object + offset);
			const auto read = engine.ReadPointerMember(object, offset);

			return raw == read ? std::format("+0x{:X} holds 0x{:016X}", offset, raw) : std::format("+0x{:X} holds 0x{:016X}, decrypted to 0x{:X}", offset, raw, read);
		}

		void AddRawData(EngineCheck& check) const
		{
			auto usedOffsets = engine.Offsets();
			auto usualConfig = engine.Config();
			usualConfig.measuredMemberOffsets.clear();

			auto usualOffsets = MemberOffsets::Compute(usualConfig);

			std::map<std::string, int> usual;
			usualOffsets.ForEach([&usual](const std::string_view className, const std::string_view memberName, const int& offset) { usual[std::format("{}.{}", className, memberName)] = offset; });

			usedOffsets.ForEach([&](const std::string_view className, const std::string_view memberName, const int& offset)
			{
				const auto member = std::format("{}.{}", className, memberName);

				if (!std::ranges::contains(check.suspects, member))
					return;

				const auto usualPlace = usual[member] < 0 ? std::string("unknown") : std::format("+0x{:X}", usual[member]);

				check.evidence.push_back(offset < 0 ? std::format("{} wasn't found in the game, the usual place is {}. If it is encrypted, set its offset together with the decryption", member, usualPlace)
													: std::format("{} is read at +0x{:X}, the usual place is {}", member, offset, usualPlace));
			});

			for (const auto& [label, address] : rawSamples)
			{
				check.evidence.push_back(std::format("Raw 8-byte values of {} at 0x{:X}:", label, address));

				for (size_t first = 0; first < rawWordCount; first += rawWordsPerLine)
				{
					auto line = std::format("  +0x{:02X}:", first * sizeof(uint64_t));

					for (size_t index = first; index < first + rawWordsPerLine; index++)
						line += std::format(" {:016X}", engine.GetProcess().Read<uint64_t>(address + index * sizeof(uint64_t)));

					check.evidence.push_back(std::move(line));
				}
			}
		}

		void AddSampleObjects()
		{
			for (size_t index = 0; index < std::min<size_t>(sample.size(), 2); index++)
				rawSamples.emplace_back("an object", sample[index]);
		}

		EngineCheck CheckObjects()
		{
			const auto all = engine.Objects().ReadAllObjectAddresses();

			std::vector<int32_t> arrayIndices;

			for (size_t index = 0; index < all.size(); index++)
			{
				if (!all[index])
					continue;

				objects.push_back(all[index]);
				arrayIndices.push_back(static_cast<int32_t>(index));
			}

			const size_t stride = std::max<size_t>(objects.size() / sampleSize, 1);
			size_t good = 0;
			size_t indexed = 0;

			std::vector<std::string> evidence;

			for (size_t index = 0; index < objects.size(); index += stride)
			{
				const auto address = objects[index];
				sample.push_back(address);
				indexed += UObject(&engine, address).Index() == arrayIndices[index];

				if (ObjectArrayDetection::HasImageVtable(engine.GetProcess(), address))
					good++;
				else if (evidence.size() < maximumEvidence)
					evidence.push_back(std::format("Entry {} is 0x{:X}, which doesn't point to an object with a vtable in the game", index, address));
			}

			auto check = Judge(good, sample.size(), requiredObjectShare, std::format("{} entries, {} of {} checked ones are objects", objects.size(), good, sample.size()));

			if (objects.size() < minimumObjectCount)
				check.state = State::Failed;

			if (check.state == State::Failed)
			{
				check.evidence = std::move(evidence);
				check.suspects = { "GObjects (the address may be wrong)", "GObjects.Address", "GObjects.Objects", "GObjects.Chunk", "GObjects.Item", "GObjects.ItemAddress", "GObjects.NumElements" };
			}
			else if (indexed * 2 < sample.size())
			{
				check.state = State::Warning;
				check.summary += std::format(", but only {} are at the position their InternalIndex says. GObjects may be another list, and the dump may miss objects", indexed);
				check.suspects = { "GObjects (the address may be wrong)", "UObject.InternalIndex" };
			}

			return check;
		}

		EngineCheck CheckClasses()
		{
			const std::unordered_set<uint64_t> known(objects.begin(), objects.end());
			const int& offset = engine.Offsets().object.classPrivate;

			size_t good = 0;
			size_t missing = 0;
			std::vector<std::string> evidence;
			std::vector<std::string> missingEvidence;

			for (const auto address : sample)
			{
				const auto objectClass = engine.ReadPointerMember(address, offset);
				uint64_t current = objectClass;
				bool reachesClass = false;
				bool isListed = true;

				for (int depth = 0; depth < 4 && ObjectArrayDetection::HasImageVtable(engine.GetProcess(), current); depth++)
				{
					isListed = isListed && known.contains(current);

					const auto next = engine.ReadPointerMember(current, offset);

					if (next == current)
					{
						reachesClass = true;
						break;
					}

					current = next;
				}

				if (reachesClass && isListed)
				{
					good++;
				}
				else if (reachesClass)
				{
					missing++;

					if (missingEvidence.size() < maximumEvidence)
						missingEvidence.push_back(std::format(
							"Object 0x{:X} \"{}\": its class is 0x{:X} \"{}\", which isn't in the list", address, Printable(UObject(&engine, address).NameString()), objectClass, Printable(UObject(&engine, objectClass).NameString())));
				}
				else if (evidence.size() < maximumEvidence)
					evidence.push_back(std::format("Object 0x{:X}: {}, which isn't a class", address, RawPointer(address, offset)));
			}

			auto check = Judge(good, sample.size(), requiredShare, std::format("{} of {} objects have a class", good, sample.size()));

			if (check.state == State::Failed)
			{
				check.evidence = std::move(evidence);
				check.suspects = { "UObject.ClassPrivate" };

				if (missing * 2 > sample.size())
				{
					check.summary = std::format("{} of {} objects have a real class that is missing from the object list, so GObjects is probably another list that holds objects", missing, sample.size());
					check.evidence = std::move(missingEvidence);
					check.suspects = { "GObjects (the address is probably wrong)", "GObjects.Objects" };
				}

				AddSampleObjects();
			}

			return check;
		}

		EngineCheck CheckNames()
		{
			size_t good = 0;
			std::set<std::string> different;
			std::vector<std::string> evidence;

			for (const auto address : sample)
			{
				const UObject object(&engine, address);
				auto name = object.NameString();

				if (IsReadable(name) && IsValidUtf8(name))
				{
					good++;
				}
				else if (evidence.size() < maximumEvidence)
				{
					const int& offset = engine.Offsets().object.namePrivate;
					evidence.push_back(
						std::format("Object 0x{:X}: +0x{:X} holds 0x{:016X}, name index 0x{:X}, text \"{}\"", address, offset, engine.GetProcess().Read<uint64_t>(address + offset), object.Name().comparisonIndex, Printable(name)));
				}

				different.insert(std::move(name));
			}

			auto check = Judge(good, sample.size(), requiredShare, std::format("{} of {} names are readable, {} different ones", good, sample.size(), different.size()));
			const bool repeatsNames = different.size() * 50 < sample.size();

			if (repeatsNames)
			{
				check.state = State::Failed;
				check.summary += ", so most objects seem to have the same name";
			}

			if (check.state == State::Passed && !CollectNamedObjects())
			{
				check.state = State::Failed;
				check.summary += std::format(", but no object is named {}", corePackagePath);

				for (size_t index = 0; index < std::min(sample.size(), maximumEvidence); index++)
					evidence.push_back(std::format("Object 0x{:X} is named \"{}\"", sample[index], Printable(UObject(&engine, sample[index]).NameString())));
			}

			if (check.state == State::Failed)
			{
				const auto firstName = engine.Names().Resolve(0);

				evidence.insert(evidence.begin(), firstName == "None" ? std::string("Name 0 is \"None\", so the name table itself is readable") : std::format("Name 0 is \"{}\", it should be \"None\"", Printable(firstName)));
				AddSampleObjects();

				check.evidence = std::move(evidence);
				check.suspects = { "UObject.NamePrivate", "FName.ComparisonIndex", "GNames (the address may be wrong)", "GNames.Address", "GNames.Block", "GNames.EntryAddress", "FName.Header", "FName.Character", "FName.Entry" };
			}

			return check;
		}

		bool CollectNamedObjects()
		{
			bool hasCorePackage = false;

			std::set<std::string_view> wanted{ "Actor", "Class" };

			for (const auto& known : KnownStructs())
				wanted.insert(known.name);

			for (const auto address : objects)
			{
				if (progress && progress->IsCancelled())
					break;

				const auto name = UObject(&engine, address).NameString();

				hasCorePackage = hasCorePackage || EngineName::Equals(name, corePackagePath);

				const auto match = std::ranges::find_if(wanted, [&name](const std::string_view wantedName) { return EngineName::Equals(name, wantedName); });

				if (match != wanted.end())
					namedObjects[std::string(*match)].push_back(address);
			}

			return hasCorePackage;
		}

		EngineCheck CheckOuters()
		{
			const std::unordered_set<uint64_t> known(objects.begin(), objects.end());
			const int& offset = engine.Offsets().object.outerPrivate;

			size_t good = 0;
			size_t withOuter = 0;
			std::vector<std::string> evidence;

			for (const auto address : sample)
			{
				uint64_t outer = engine.ReadPointerMember(address, offset);
				withOuter += outer != 0;

				int depth = 0;

				while (outer && known.contains(outer) && depth < maximumOuterDepth)
				{
					outer = engine.ReadPointerMember(outer, offset);
					depth++;
				}

				if (!outer)
					good++;
				else if (evidence.size() < maximumEvidence)
					evidence.push_back(std::format("Object 0x{:X} \"{}\": {}, and following it doesn't end at a package", address, Printable(UObject(&engine, address).NameString()), RawPointer(address, offset)));
			}

			auto check = Judge(good, sample.size(), requiredShare, std::format("{} of {} outer chains end at a package", good, sample.size()));

			if (withOuter * 2 < sample.size())
			{
				check.state = State::Failed;
				check.summary += std::format(", but only {} objects have an outer", withOuter);
			}

			if (check.state == State::Failed)
			{
				check.evidence = std::move(evidence);
				check.suspects = { "UObject.OuterPrivate" };
				AddSampleObjects();
			}

			return check;
		}

		[[nodiscard]] std::optional<UObject> FindInPackage(const std::string& name, const std::string_view path) const
		{
			const auto candidates = namedObjects.find(name);

			if (candidates == namedObjects.end())
				return std::nullopt;

			for (const auto address : candidates->second)
			{
				const UObject object(&engine, address);

				if (EngineName::Equals(object.PathName(), std::format("{}.{}", path, name)))
					return object;
			}

			return std::nullopt;
		}

		EngineCheck CheckHierarchy()
		{
			const auto classObject = FindInPackage("Class", corePackagePath);

			if (!classObject)
				return { .state = State::Failed, .summary = "/Script/CoreUObject.Class wasn't found", .suspects = { "UObject.OuterPrivate", "UObject.NamePrivate" } };

			std::string chain = "Class";
			auto super = classObject->As<UStruct>().Super();

			for (int depth = 0; super && depth < maximumOuterDepth; depth++)
			{
				chain += " -> " + Printable(super.NameString());
				super = super.Super();
			}

			const bool isComplete = chain.contains("Struct") && chain.contains("Field") && EngineName::Equals(std::string_view(chain).substr(chain.size() - std::min<size_t>(chain.size(), 6)), "Object");

			EngineCheck check{ .state = isComplete ? State::Passed : State::Failed, .summary = chain };

			if (!isComplete)
			{
				const int& offset = engine.Offsets().structure.superStruct;

				check.summary += ", expected Class -> Struct -> Field -> Object";
				check.evidence.push_back(std::format("Class at 0x{:X}: {}", classObject->Address(), RawPointer(classObject->Address(), offset)));
				check.suspects = { "UStruct.SuperStruct" };
				rawSamples.emplace_back("Class", classObject->Address());
			}

			return check;
		}

		EngineCheck CheckStructs()
		{
			size_t found = 0;
			size_t good = 0;

			EngineCheck check;
			std::set<std::string> suspects;

			const bool usesFields = engine.UsesFieldProperties();
			const std::string propertyType = usesFields ? "FProperty" : "UProperty";

			for (const auto& known : KnownStructs())
			{
				const auto object = FindInPackage(std::string(known.name), corePackagePath);

				if (!object)
					continue;

				found++;

				const auto structure = object->As<UStruct>();
				const auto properties = structure.Properties();
				const int size = structure.PropertiesSize();

				std::string description = std::format("{} at 0x{:X}: size {}", known.name, object->Address(), size);
				std::set<int> offsets;
				std::set<int> sizes;
				bool namesMatch = properties.size() == known.members.size();

				for (size_t index = 0; index < properties.size() && index < known.members.size() * 2; index++)
				{
					const auto& property = properties[index];
					const auto name = property.Name();

					description += std::format(", {} at 0x{:X} ({} bytes)", Printable(name), property.Offset(), property.ElementSize());
					offsets.insert(property.Offset());
					sizes.insert(property.ElementSize());
					namesMatch = namesMatch && IsReadable(name);
				}

				const int memberSize = sizes.size() == 1 ? *sizes.begin() : 0;
				const bool sizesMatch = memberSize == 1 || memberSize == 4 || memberSize == 8;
				const bool structSizeMatches = sizesMatch && size == memberSize * static_cast<int>(known.members.size());

				std::set<int> expectedOffsets;

				for (size_t index = 0; index < known.members.size(); index++)
					expectedOffsets.insert(static_cast<int>(index) * memberSize);

				const bool offsetsMatch = offsets == expectedOffsets;

				if (namesMatch && sizesMatch && structSizeMatches && offsetsMatch)
				{
					good++;
					continue;
				}

				check.evidence.push_back(description);

				if (rawSamples.empty())
				{
					rawSamples.emplace_back(std::string(known.name), object->Address());

					for (size_t index = 0; index < std::min<size_t>(properties.size(), 2); index++)
						rawSamples.emplace_back(std::format("{}.{}", known.name, Printable(properties[index].Name())), properties[index].Address());
				}

				if (properties.size() != known.members.size())
					suspects.insert(usesFields ? std::initializer_list<std::string>{ "UStruct.ChildProperties", "FField.Next" } : std::initializer_list<std::string>{ "UStruct.Children", "UField.Next" });
				else if (!namesMatch)
					suspects.insert(usesFields ? "FField.NamePrivate" : "UObject.NamePrivate");

				if (properties.empty())
					continue;

				if (!sizesMatch)
					suspects.insert(propertyType + ".ElementSize");
				else if (!structSizeMatches)
					suspects.insert("UStruct.PropertiesSize");

				if (!offsetsMatch)
					suspects.insert(propertyType + ".Offset_Internal");
			}

			check.summary = std::format("{} of {} known structs (Vector, Color, Guid ...) have the expected members", good, found);
			check.state = found == 0 ? State::Warning : good * 2 >= found ? State::Passed : State::Failed;

			if (check.state == State::Failed)
				check.suspects.assign(suspects.begin(), suspects.end());

			return check;
		}

		EngineCheck CheckFunctions()
		{
			const auto actor = FindInPackage("Actor", "/Script/Engine");

			if (!actor)
				return { .state = State::Warning, .summary = "/Script/Engine.Actor wasn't found" };

			size_t functionCount = 0;
			size_t nativeCount = 0;
			std::vector<std::string> evidence;

			for (const auto& field : actor->As<UStruct>().ChildFields())
			{
				if (!field.IsA("Function"))
					continue;

				functionCount++;

				const auto code = field.As<UFunction>().NativeFunction();

				if (engine.GetProcess().IsInsideGameModule(code))
					nativeCount++;
				else if (evidence.size() < maximumEvidence)
					evidence.push_back(std::format("{} at 0x{:X}: {}", Printable(field.NameString()), field.Address(), RawPointer(field.Address(), engine.Offsets().function.func)));
			}

			EngineCheck check{ .state = Share(nativeCount, functionCount) >= requiredShare ? State::Passed : State::Warning, .summary = std::format("Actor has {} functions, {} with code in the game", functionCount, nativeCount) };

			if (check.state == State::Warning)
			{
				check.evidence = std::move(evidence);
				check.suspects = functionCount == 0 ? std::vector<std::string>{ "UStruct.Children", "UField.Next" } : std::vector<std::string>{ "UFunction.Func" };
			}

			return check;
		}

		Engine& engine;
		const DumpProgress* progress;
		std::vector<uint64_t> objects;
		std::vector<uint64_t> sample;
		std::vector<std::pair<std::string, uint64_t>> rawSamples;
		std::map<std::string, std::vector<uint64_t>> namedObjects;
	};
}

namespace EngineChecks
{
	std::vector<EngineCheck> Run(Engine& engine, const DumpProgress* progress)
	{
		return Runner(engine, progress).Run();
	}

	const EngineCheck* FirstFailure(const std::vector<EngineCheck>& checks)
	{
		const auto failed = std::ranges::find(checks, State::Failed, &EngineCheck::state);

		return failed == checks.end() ? nullptr : &*failed;
	}

	std::string Describe(const std::vector<EngineCheck>& checks)
	{
		std::string text;

		for (const auto& check : checks)
		{
			const auto* state = check.state == State::Passed ? "ok" : check.state == State::Warning ? "warning" : check.state == State::Failed ? "FAILED" : "skipped";
			text += std::format("[{}] {}: {}\n", state, check.name, check.summary);

			for (const auto& line : check.evidence)
				text += "    " + line + "\n";

			if (!check.suspects.empty())
			{
				text += "    Likely causes: ";

				for (size_t index = 0; index < check.suspects.size(); index++)
					text += (index == 0 ? "" : ", ") + check.suspects[index];

				text += "\n";
			}
		}

		return text;
	}
}
