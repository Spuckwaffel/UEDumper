#include "Core/Export/Languages/TypeModel.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Base/Logger.hpp"
#include "Core/Engine/Decryption.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <optional>

namespace Languages
{
	namespace
	{
		constexpr uint64_t outParmFlag = 0x0000000000000100;
		constexpr int weakPointerSize = 8;
		constexpr int setLinksSize = 8;
		constexpr size_t maximumNameLength = 200;

		constexpr std::string_view customPathPrefix = "/Custom/";
		constexpr std::string_view basicPackageName = "BasicType";

		int AlignUp(const int value, const int alignment)
		{
			return (value + alignment - 1) / alignment * alignment;
		}

		bool IsCustom(const Reflection::Struct& structure)
		{
			return structure.fullName.starts_with(customPathPrefix);
		}

		std::optional<ScalarKind> ScalarFromName(const std::string_view name)
		{
			constexpr std::array<std::pair<std::string_view, ScalarKind>, 14> kinds{ {
				{ "int8_t", ScalarKind::Int8 },
				{ "int16_t", ScalarKind::Int16 },
				{ "int32_t", ScalarKind::Int32 },
				{ "int64_t", ScalarKind::Int64 },
				{ "uint8_t", ScalarKind::UInt8 },
				{ "uint16_t", ScalarKind::UInt16 },
				{ "uint32_t", ScalarKind::UInt32 },
				{ "uint64_t", ScalarKind::UInt64 },
				{ "float", ScalarKind::Float },
				{ "double", ScalarKind::Double },
				{ "unsigned char", ScalarKind::UInt8 },
				{ "char", ScalarKind::UInt8 },
				{ "int", ScalarKind::Int32 },
				{ "TObjectID", ScalarKind::UInt32 },
			} };

			const auto found = std::ranges::find(kinds, name, &std::pair<std::string_view, ScalarKind>::first);

			return found == kinds.end() ? std::nullopt : std::optional(found->second);
		}

		ValueType Scalar(const ScalarKind kind)
		{
			return { .shape = Shape::Scalar, .scalar = kind, .size = SizeOf(kind), .alignment = SizeOf(kind) };
		}

		ValueType Bytes(const int size, const int alignment = 1)
		{
			return { .shape = Shape::Bytes, .size = size, .alignment = std::max(alignment, 1) };
		}

		std::string EscapeText(const std::string_view text)
		{
			std::string escaped;

			for (const char character : text)
			{
				if (character == '"' || character == '\\')
					escaped += '\\';

				escaped += character;
			}

			return escaped;
		}

		std::string UniqueFileName(const std::string_view packageName, std::unordered_set<std::string>& usedNames)
		{
			const auto name = SafeName(packageName, {});
			const auto lowercase = [](std::string text)
			{
				std::ranges::transform(text, text.begin(), EngineName::Fold);
				return text;
			};

			auto candidate = name;

			for (int number = 2; !usedNames.insert(lowercase(candidate)).second; number++)
				candidate = std::format("{}_{}", name, number);

			return candidate;
		}
	}

	std::string NameSet::Add(std::string name)
	{
		if (used.insert(name).second)
			return name;

		for (int number = 2;; number++)
		{
			auto candidate = std::format("{}_{}", name, number);

			if (used.insert(candidate).second)
				return candidate;
		}
	}

	TypeModel::TypeModel(const Reflection::Database& database, const MemberOffsets& offsets, const NameRules& rules) : rules(rules), nameSize(offsets.name.record.size), containerSize(database.ContainerSize())
	{
		NameTypes(database);

		std::unordered_set<std::string> fileNames;
		int bytesFields = 0;

		for (const auto& source : database.Packages())
		{
			Package package{ .name = source.packageName };

			for (const auto* structure : source.combinedStructsAndClasses)
			{
				if (!structNames.contains(structure))
					continue;

				Type type{
					.source = structure,
					.name = NameOf(*structure),
					.path = EscapeText(structure->fullName),
					.base = structure->inherited && !structure->supers.empty() && structNames.contains(structure->supers.front()) ? structure->supers.front() : nullptr,
					.isObject = IsObject(*structure),
					.size = std::max(structure->maxSize, 1),
					.stride = std::max(structure->size, 1),
				};

				type.baseSize = type.base ? std::max(type.base->maxSize, 1) : 0;
				type.size = std::max(type.size, type.baseSize);
				type.fields = FieldsOf(*structure, type.size, type.name);

				bytesFields += static_cast<int>(std::ranges::count_if(type.fields, [](const Field& field) { return field.bit < 0 && field.type.shape == Shape::Bytes; }));

				package.types.push_back(std::move(type));
			}

			for (const auto& enumeration : source.enums)
			{
				if (!enumNames.contains(&enumeration))
					continue;

				EnumType type{ .source = &enumeration, .name = NameOf(enumeration), .scalar = ScalarOfEnum(enumeration) };
				NameSet entryNames(rules.memberNames);

				for (const auto& [name, value] : enumeration.members)
					type.entries.push_back({ entryNames.Add(SafeName(name, rules.keywords)), value });

				package.enums.push_back(std::move(type));
			}

			if (package.types.empty() && package.enums.empty())
				continue;

			package.fileName = UniqueFileName(package.name, fileNames);

			for (size_t index = 0; index < package.types.size(); index++)
			{
				typesByName.emplace(package.types[index].name, std::pair(packages.size(), index));
				typesBySource.emplace(package.types[index].source, std::pair(packages.size(), index));
			}

			packages.push_back(std::move(package));
		}

		Logger::Log(LogLevel::Debug, "EXPORT", "%d members have no typed form and are written as bytes", bytesFields);
	}

	void TypeModel::NameTypes(const Reflection::Database& database)
	{
		NameSet names(rules.coreTypes);

		for (const auto& package : database.Packages())
		{
			for (const auto* structure : package.combinedStructsAndClasses)
			{
				if (package.packageName == basicPackageName && IsCustom(*structure) && std::ranges::contains(rules.coreTypes, structure->cppName))
					continue;

				if (structure->cppName.starts_with('T') && IsCustom(*structure))
					continue;

				structNames.emplace(structure, names.Add(SafeName(structure->cppName, rules.keywords)));

				if (structure->isClass && !IsCustom(*structure))
					objects.insert(structure);
			}

			for (const auto& enumeration : package.enums)
				enumNames.emplace(&enumeration, names.Add(SafeName(enumeration.cppName, rules.keywords)));
		}
	}

	std::vector<Field> TypeModel::FieldsOf(const Reflection::Struct& structure, const int typeSize, const std::string& typeName) const
	{
		std::vector<Field> fields;
		NameSet names(rules.memberNames);

		if (rules.rejectsOwnTypeName)
			(void)names.Add(typeName);

		for (const auto& member : structure.definedMembers)
		{
			if (member.missed || member.offset < 0 || member.size <= 0)
				continue;

			const int size = member.isBit ? 1 : member.size;

			if (member.offset + size > typeSize)
			{
				Logger::Log(LogLevel::Warning, "EXPORT", "%s.%s lies outside of its type and is left out", structure.cppName.c_str(), member.name.c_str());
				continue;
			}

			Field field{
				.source = &member,
				.name = names.Add(SafeName(member.name, rules.keywords)),
				.comment = member.type.ToCpp(false),
				.offset = member.offset,
			};

			if (member.isBit)
			{
				field.type = { .shape = Shape::Bool, .size = 1 };
				field.bit = member.bitOffset;
				fields.push_back(std::move(field));
				continue;
			}

			const int count = std::max(member.arrayDim, 1);
			const bool isDivisible = member.size % count == 0;

			field.type = isDivisible ? Resolve(member.type, member.size / count) : Bytes(member.size);
			field.count = isDivisible ? count : 1;

			if (field.type.shape == Shape::Struct && field.count > 1 && field.type.structure->size != field.type.structure->maxSize)
				field.type = Bytes(field.type.size);

			if (field.type.shape == Shape::Bytes && field.count > 1)
			{
				field.type = Bytes(member.size);
				field.count = 1;
			}

			if (field.count > 1)
				field.comment += std::format("[{}]", field.count);

			fields.push_back(std::move(field));
		}

		return fields;
	}

	ValueType TypeModel::ResolveContainer(const Reflection::FieldType& type, const int size) const
	{
		if (type.name == "TArray" && type.subTypes.size() == 1 && size == pointerSize + 8)
		{
			auto element = ResolveElement(type.subTypes.front());

			if (element.size <= 0)
				return Bytes(size, pointerSize);

			const int stride = element.shape == Shape::Struct ? element.structure->size : element.size;

			return { .shape = Shape::Array, .size = size, .alignment = pointerSize, .arguments = { std::move(element) }, .stride = std::max(stride, 1) };
		}

		const bool isMap = type.name == "TMap" && type.subTypes.size() == 2;
		const bool isSet = type.name == "TSet" && type.subTypes.size() == 1;

		if ((!isMap && !isSet) || size != containerSize || pointerSize != 8)
			return Bytes(size, pointerSize);

		std::vector<ValueType> arguments;
		int elementSize = 0;
		int alignment = 4;
		int valueOffset = 0;

		for (const auto& subType : type.subTypes)
		{
			auto argument = ResolveElement(subType);

			if (argument.size <= 0)
				return Bytes(size, pointerSize);

			valueOffset = AlignUp(elementSize, argument.alignment);
			elementSize = valueOffset + argument.size;
			alignment = std::max(alignment, argument.alignment);
			arguments.push_back(std::move(argument));
		}

		const bool isCompact = containerSize == Reflection::compactContainerSize;
		const int pairAlignment = isMap ? std::max(arguments[0].alignment, arguments[1].alignment) : arguments[0].alignment;
		const int pairSize = AlignUp(elementSize, pairAlignment);
		const int stride = isCompact ? pairSize : AlignUp(AlignUp(pairSize, 4) + setLinksSize, alignment);

		return { .shape = isMap ? Shape::Map : Shape::Set, .size = size, .alignment = pointerSize, .arguments = std::move(arguments), .valueOffset = isMap ? valueOffset : 0, .stride = stride };
	}

	ValueType TypeModel::ResolveElement(const Reflection::FieldType& type) const
	{
		int size = type.size;

		if (type.IsPointer() || type.name.ends_with('*'))
			size = pointerSize;
		else if (type.info && type.info->structure && !IsCustom(*type.info->structure))
			size = type.info->structure->size;
		else if (type.info && type.info->structure && size <= 0)
			size = type.info->structure->size;
		else if (type.info && type.info->enumeration && size <= 0)
			size = SizeOf(ScalarOfEnum(*type.info->enumeration));
		else if (type.name == "bool")
			size = 1;
		else if (const auto scalar = ScalarFromName(type.name))
			size = SizeOf(*scalar);

		auto resolved = Resolve(type, size);

		if (type.alignment > resolved.alignment)
			resolved.alignment = type.alignment;

		return resolved;
	}

	ValueType TypeModel::Resolve(const Reflection::FieldType& type, const int size) const
	{
		const auto fallback = [&] { return Bytes(size, type.alignment); };

		if (type.name == "bool")
			return size == 1 ? ValueType{ .shape = Shape::Bool, .size = 1 } : fallback();

		if (const auto scalar = ScalarFromName(type.name))
			return size == SizeOf(*scalar) ? Scalar(*scalar) : fallback();

		if (type.name.ends_with('*'))
			return size == pointerSize ? ValueType{ .shape = Shape::RawPointer, .size = size, .alignment = size } : fallback();

		if (type.IsPointer())
		{
			if (size != pointerSize)
				return fallback();

			const bool isKnown = type.info && type.info->structure && structNames.contains(type.info->structure);

			return { .shape = isKnown ? Shape::Pointer : Shape::RawPointer, .size = size, .alignment = size, .structure = isKnown ? type.info->structure : nullptr };
		}

		if (type.name == "FString")
			return size == pointerSize + 8 ? ValueType{ .shape = Shape::String, .size = size, .alignment = pointerSize } : fallback();

		if (type.name == "FName")
			return size == nameSize ? ValueType{ .shape = Shape::Name, .size = size, .alignment = 4 } : fallback();

		if (type.name == "TArray" || type.name == "TMap" || type.name == "TSet")
			return ResolveContainer(type, size);

		const auto classArgument = [&]() -> const Reflection::Struct*
		{
			if (type.subTypes.size() != 1)
				return nullptr;

			const auto* info = type.subTypes.front().info;

			return info && info->structure && objects.contains(info->structure) ? info->structure : nullptr;
		};

		if (type.name == "TWeakObjectPtr" && size == weakPointerSize)
		{
			if (const auto* structure = classArgument())
				return { .shape = Shape::WeakPointer, .size = size, .alignment = 4, .structure = structure };
		}

		if (type.name == "TScriptInterface" && size == pointerSize * 2)
		{
			if (const auto* structure = classArgument())
				return { .shape = Shape::Interface, .size = size, .alignment = pointerSize, .structure = structure };
		}

		if (type.name == "TEnumAsByte" && type.subTypes.size() == 1 && size == 1)
		{
			const auto* info = type.subTypes.front().info;

			if (info && info->enumeration && enumNames.contains(info->enumeration) && SizeOf(ScalarOfEnum(*info->enumeration)) == 1)
				return { .shape = Shape::Enum, .scalar = ScalarOfEnum(*info->enumeration), .size = 1, .enumeration = info->enumeration };

			return Scalar(ScalarKind::UInt8);
		}

		if (!type.info)
			return fallback();

		if (const auto* enumeration = type.info->enumeration; enumeration && enumNames.contains(enumeration))
		{
			const auto scalar = ScalarOfEnum(*enumeration);

			if (SizeOf(scalar) == size)
				return { .shape = Shape::Enum, .scalar = scalar, .size = size, .alignment = size, .enumeration = enumeration };
		}

		const auto* structure = type.info->structure;

		if (structure && structNames.contains(structure) && !objects.contains(structure) && (size == structure->maxSize || size == structure->size))
			return { .shape = Shape::Struct, .size = size, .alignment = std::max({ type.alignment, structure->minAlignment, 1 }), .structure = structure };

		return fallback();
	}

	void TypeModel::AddDecryption(const DecryptionWriter::Plan& plan)
	{
		hasNameHooks = !plan.nameFields.empty() && nameSize >= 8;

		std::unordered_map<std::string, std::string> functions;

		for (const auto& member : plan.members)
		{
			if (!member.hookFunction.empty())
				functions.emplace(member.name, member.name);
		}

		if (functions.empty() && !hasNameHooks)
			return;

		for (auto& package : packages)
		{
			for (auto& type : package.types)
			{
				RestoreHiddenTypes(type, functions);
				type.hooks = OwnHooks(type, functions);
				type.locatedMembers = LocatedMembers(type, functions);
			}
		}

		std::unordered_set<const Reflection::Struct*> finishedTypes;

		const auto addNested = [&](const auto& self, Type& type) -> void
		{
			if (!finishedTypes.insert(type.source).second)
				return;

			for (const auto& field : type.fields)
			{
				if (field.bit >= 0 || field.type.shape != Shape::Struct)
					continue;

				auto& [packageIndex, typeIndex] = typesBySource.at(field.type.structure);
				auto& nested = packages[packageIndex].types[typeIndex];
				self(self, nested);

				for (const auto* ancestor = nested.base; ancestor;)
				{
					auto& [basePackage, baseIndex] = typesBySource.at(ancestor);
					auto& base = packages[basePackage].types[baseIndex];
					self(self, base);
					ancestor = base.base;
				}

				const auto nestedHooks = HooksOf(nested);

				for (int index = 0; index < field.count; index++)
				{
					const int elementOffset = field.offset + index * field.type.size;

					for (const auto& hook : nestedHooks)
					{
						if (hook.offset + hook.size <= field.type.size && !std::ranges::contains(type.hooks, elementOffset + hook.offset, &MemberHook::offset))
							type.hooks.push_back({ elementOffset + hook.offset, hook.size, hook.function });
					}
				}
			}

			std::ranges::sort(type.hooks, {}, &MemberHook::offset);
		};

		for (auto& package : packages)
		{
			for (auto& type : package.types)
				addNested(addNested, type);
		}
	}

	void TypeModel::RestoreHiddenTypes(Type& type, const std::unordered_map<std::string, std::string>& functions) const
	{
		for (auto& field : type.fields)
		{
			const auto path = type.source->cppName + "." + field.source->name;
			const bool isBytes = field.bit < 0 && field.type.size == 1 && field.type.shape != Shape::Bool || field.type.shape == Shape::Bytes;

			if (!isBytes || !functions.contains(DecryptionWriter::ApiName(path)))
				continue;

			const int size = field.Size();
			const auto structName = path == Decryption::relativeLocationPath ? "FVector" : path == Decryption::componentToWorldPath ? "FTransform" : "";
			const auto structure = typesByName.find(structName);

			if (structure != typesByName.end())
			{
				const auto* source = packages[structure->second.first].types[structure->second.second].source;

				if (size == source->maxSize)
				{
					field.type = { .shape = Shape::Struct, .size = size, .alignment = std::max(source->minAlignment, 1), .structure = source };
					field.count = 1;
				}
			}
			else if (size == pointerSize)
			{
				field.type = { .shape = Shape::RawPointer, .size = size, .alignment = size };
				field.count = 1;
			}
		}
	}

	std::vector<MemberHook> TypeModel::OwnHooks(const Type& type, const std::unordered_map<std::string, std::string>& functions) const
	{
		constexpr int hookValueSize = 8;
		constexpr int vectorComponents = 3;
		constexpr int transformComponents = 12;

		std::vector<MemberHook> hooks;

		const auto addHook = [&hooks](const int offset, const int size, const std::string& function)
		{
			if (!std::ranges::contains(hooks, offset, &MemberHook::offset))
				hooks.push_back({ offset, size, function });
		};

		for (const auto& field : type.fields)
		{
			if (field.bit >= 0)
				continue;

			const auto path = type.source->cppName + "." + field.source->name;
			const auto functionOf = [&functions, &path](const std::string_view suffix)
			{
				const auto found = functions.find(DecryptionWriter::ApiName(path + std::string(suffix)));

				return found == functions.end() ? std::string() : found->second;
			};

			if (field.source->type.kind == PropertyKind::ArrayProperty && field.count == 1)
			{
				const std::tuple<std::string_view, int, int> parts[] = {
					{ "", 0, pointerSize },
					{ "_Num", pointerSize, 4 },
					{ "_Max", pointerSize + 4, 4 },
				};

				for (const auto& [suffix, offset, size] : parts)
				{
					if (const auto function = functionOf(suffix); !function.empty())
						addHook(field.offset + offset, size, function);
				}

				continue;
			}

			const int elementSize = field.type.size;

			if (const auto function = functionOf(""); !function.empty())
			{
				if (path == Decryption::relativeLocationPath || path == Decryption::componentToWorldPath)
				{
					const bool holdsFloats = field.Size() == vectorComponents * 4 || field.Size() == transformComponents * 4;
					const int numberSize = holdsFloats ? 4 : 8;

					for (int offset = 0; offset + numberSize <= field.Size(); offset += numberSize)
						addHook(field.offset + offset, numberSize, function);

					continue;
				}

				if (field.Size() <= hookValueSize)
				{
					addHook(field.offset, field.Size(), function);
					continue;
				}

				if (elementSize > hookValueSize || elementSize == 1)
				{
					Logger::Log(LogLevel::Warning, "EXPORT", "%s is larger than 8 bytes and isn't decrypted in the MDK", path.c_str());
					continue;
				}

				for (int index = 0; index < field.count; index++)
					addHook(field.offset + index * elementSize, elementSize, function);

				continue;
			}

			if (hasNameHooks && field.type.shape == Shape::Name)
			{
				for (int index = 0; index < field.count; index++)
					addHook(field.offset + index * elementSize, std::min(elementSize, hookValueSize), "FNameRecord");
			}
		}

		return hooks;
	}

	std::vector<LocatedMember> TypeModel::LocatedMembers(const Type& type, const std::unordered_map<std::string, std::string>& functions) const
	{
		std::vector<LocatedMember> members;

		const auto functionOf = [&functions](const std::string_view hookName)
		{
			const auto found = functions.find(DecryptionWriter::ApiName(hookName));

			return found == functions.end() ? std::string() : found->second;
		};

		const auto locate = [&](const std::string_view hookName, const std::string& name, const LocatedKind kind, const std::string& typeName, const std::string_view memberPath = {}, const int numberCount = 1)
		{
			const auto function = functionOf(hookName);

			if (function.empty() || hookName.substr(0, hookName.find('.')) != type.source->cppName)
				return;

			members.push_back({ .kind = LocatedKind::Address, .name = name + "Address", .function = function });

			const auto valueType = typesByName.find(typeName);

			if (valueType == typesByName.end())
			{
				Logger::Log(LogLevel::Warning, "EXPORT", "%s only gets %sAddress: %s isn't in the dump", type.name.c_str(), name.c_str(), typeName.c_str());
				return;
			}

			const auto& target = packages[valueType->second.first].types[valueType->second.second];
			const auto numbersFunction = memberPath.empty() ? std::string() : functionOf(memberPath);

			members.push_back({ .kind = kind, .name = name, .function = numbersFunction, .typeName = typeName, .size = target.size, .stride = target.stride, .numberSize = target.size / numberCount });
		};

		locate(Decryption::boneTransformsAddressHook, "GetComponentSpaceTransforms", LocatedKind::Array, "FTransform");
		locate(Decryption::referenceSkeletonAddressHook, "GetRefSkeleton", LocatedKind::Value, "FReferenceSkeleton");
		locate(Decryption::relativeLocationAddressHook, "GetRelativeLocation", LocatedKind::Value, "FVector", Decryption::relativeLocationPath, 3);
		locate(Decryption::componentToWorldAddressHook, "GetComponentToWorld", LocatedKind::Value, "FTransform", Decryption::componentToWorldPath, 12);

		const auto nameFunction = functionOf(Decryption::playerNameHook);

		if (!nameFunction.empty() && Decryption::playerNameHook.substr(0, Decryption::playerNameHook.find('.')) == type.source->cppName)
		{
			const auto nameField =
				std::ranges::find_if(type.fields, [this](const Field& field) { return field.Size() == pointerSize + 8 && (EngineName::Equals(field.name, "PlayerNamePrivate") || EngineName::Equals(field.name, "PlayerName")); });

			if (nameField != type.fields.end())
				members.push_back({ .kind = LocatedKind::PlayerName, .name = "GetPlayerName", .function = nameFunction, .offset = nameField->offset });
		}

		return members;
	}

	std::vector<MemberHook> TypeModel::HooksOf(const Type& type) const
	{
		auto hooks = type.hooks;

		for (const auto* base = type.base ? Find(*type.base) : nullptr; base; base = base->base ? Find(*base->base) : nullptr)
			hooks.insert(hooks.end(), base->hooks.begin(), base->hooks.end());

		return hooks;
	}

	bool TypeModel::HasHooks(const ValueType& type) const
	{
		if (type.shape == Shape::Name)
			return hasNameHooks;

		return type.shape == Shape::Struct && !HooksOf(*Find(*type.structure)).empty();
	}

	bool TypeModel::IsEncrypted(const Type& type, const Field& field) const
	{
		return std::ranges::any_of(type.hooks, [&field](const MemberHook& hook) { return hook.offset < field.offset + field.Size() && hook.offset + hook.size > field.offset; });
	}

	const Type* TypeModel::Find(const Reflection::Struct& structure) const
	{
		const auto found = typesBySource.find(&structure);

		return found == typesBySource.end() ? nullptr : &packages[found->second.first].types[found->second.second];
	}

	const Field* TypeModel::FindField(const std::string_view typeName, const std::string_view fieldName) const
	{
		const auto found = typesByName.find(std::string(typeName));
		if (found == typesByName.end())
			return nullptr;

		const auto& type = packages[found->second.first].types[found->second.second];
		const auto field = std::ranges::find_if(type.fields, [fieldName](const Field& candidate) { return EngineName::Equals(candidate.name, fieldName); });

		return field == type.fields.end() ? nullptr : &*field;
	}

	std::string SafeName(const std::string_view name, const std::span<const std::string_view> keywords)
	{
		std::string result;
		result.reserve(name.size() + 1);

		for (const char character : name)
		{
			if (character == ' ')
				continue;

			const bool isPlain = static_cast<unsigned char>(character) < 0x80 && std::isalnum(static_cast<unsigned char>(character));
			result += isPlain ? character : '_';
		}

		if (result.empty() || result == "_")
			result = "Unnamed";

		if (result.size() > maximumNameLength)
			result.resize(maximumNameLength);

		if (std::isdigit(static_cast<unsigned char>(result.front())))
			result.insert(0, 1, '_');

		if (std::ranges::contains(keywords, result))
			result += '_';

		return result;
	}

	std::string IndentWithSpaces(const std::string_view source, const int removedTabs)
	{
		std::string result;
		result.reserve(source.size() * 2);

		for (size_t position = 0; position < source.size();)
		{
			const auto lineEnd = std::min(source.find('\n', position), source.size() - 1) + 1;
			const auto line = source.substr(position, lineEnd - position);
			const auto tabs = std::min(line.find_first_not_of('\t'), line.size());
			const auto keptTabs = tabs - std::min(tabs, static_cast<size_t>(removedTabs));

			result.append(keptTabs * 4, ' ');
			result += line.substr(tabs);
			position = lineEnd;
		}

		return result;
	}

	ScalarKind ScalarOfEnum(const Reflection::Enum& enumeration)
	{
		return ScalarFromName(enumeration.type).value_or(ScalarKind::UInt8);
	}

	int SizeOf(const ScalarKind kind)
	{
		switch (kind)
		{
		case ScalarKind::Int8:
		case ScalarKind::UInt8: return 1;
		case ScalarKind::Int16:
		case ScalarKind::UInt16: return 2;
		case ScalarKind::Int32:
		case ScalarKind::UInt32:
		case ScalarKind::Float: return 4;
		case ScalarKind::Int64:
		case ScalarKind::UInt64:
		case ScalarKind::Double: return 8;
		}

		return 1;
	}

	bool IsUnsigned(const ScalarKind kind)
	{
		return kind == ScalarKind::UInt8 || kind == ScalarKind::UInt16 || kind == ScalarKind::UInt32 || kind == ScalarKind::UInt64;
	}

	std::string EnumLiteral(const ScalarKind kind, const int64_t value)
	{
		const int unusedBits = 64 - SizeOf(kind) * 8;

		if (IsUnsigned(kind))
			return std::to_string(static_cast<uint64_t>(value) << unusedBits >> unusedBits);

		return std::to_string(static_cast<int64_t>(static_cast<uint64_t>(value) << unusedBits) >> unusedBits);
	}

	std::string Signature(const Reflection::Function& function)
	{
		auto text = function.returnType.ToCpp(false) + " " + function.cppName + "(";

		for (size_t index = 0; index < function.parameters.size(); index++)
		{
			const auto& parameter = function.parameters[index];

			if (index > 0)
				text += ", ";

			text += parameter.type.ToCpp(false);

			if (parameter.arrayDim > 1)
				text += '*';
			else if (parameter.propertyFlags & outParmFlag)
				text += '&';

			text += " " + parameter.name;
		}

		return text + ") " + function.OffsetText();
	}
}
