#include "Core/Dump/NameMatching.hpp"

#include "Core/Base/TextHelpers.hpp"
#include "Core/Reflection/FieldType.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>
#include <optional>
#include <ranges>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace
{
	constexpr int anchorScore = 64;
	constexpr int typeScore = 4;
	constexpr int sizeScore = 1;
	constexpr int matchingRounds = 4;
	constexpr std::string_view luaCopySuffix = "__LuaFunction";

	struct ReferenceMember
	{
		std::string name;
		std::string type;
		int64_t size = 0;
	};

	struct ReferenceFunction
	{
		std::string name;
		std::string signature;
		std::vector<std::string> parameterNames;
	};

	struct ReferenceType
	{
		std::vector<ReferenceMember> members;
		std::vector<ReferenceFunction> functions;
	};

	struct Reference
	{
		std::unordered_map<std::string, ReferenceType> types;
		std::unordered_set<std::string> names;
	};

	struct PoolNames
	{
		std::unordered_set<std::string> names;
		std::unordered_map<std::string, std::string> bySanitizedName;
	};

	using Votes = std::unordered_map<std::string, std::map<std::string, int>>;

	std::string NormalizedTypeName(std::string name)
	{
		while (!name.empty() && (name.back() == '*' || name.back() == '&' || name.back() == ' '))
			name.pop_back();

		static const std::unordered_map<std::string, std::string> aliases{
			{ "unsigned char", "uint8" },
			{ "uint8_t", "uint8" },
			{ "char", "int8" },
			{ "signed char", "int8" },
			{ "int8_t", "int8" },
			{ "unsigned short", "uint16" },
			{ "uint16_t", "uint16" },
			{ "short", "int16" },
			{ "int16_t", "int16" },
			{ "unsigned int", "uint32" },
			{ "uint32_t", "uint32" },
			{ "int", "int32" },
			{ "int32_t", "int32" },
			{ "unsigned long long", "uint64" },
			{ "uint64_t", "uint64" },
			{ "unsigned __int64", "uint64" },
			{ "long long", "int64" },
			{ "int64_t", "int64" },
			{ "__int64", "int64" },
		};

		if (const auto alias = aliases.find(name); alias != aliases.end())
			return alias->second;

		constexpr std::string_view placeholderSuffix = "Property_";

		if (name.ends_with(placeholderSuffix))
			name.erase(name.size() - placeholderSuffix.size());

		return name;
	}

	std::string TypeKey(const Reflection::FieldType& type)
	{
		std::string key = NormalizedTypeName(type.name);

		if (type.IsPointer())
			key += '*';

		if (!type.IsDelegate() && !type.subTypes.empty())
		{
			key += '<';

			for (size_t index = 0; index < type.subTypes.size(); index++)
				key += (index ? "," : "") + TypeKey(type.subTypes[index]);

			key += '>';
		}

		return key;
	}

	std::string ReferenceTypeKey(const nlohmann::json& type)
	{
		if (!type.is_array() || type.size() < 4 || !type[0].is_string())
			return {};

		std::string key = NormalizedTypeName(type[0].get<std::string>());

		if (type[2].is_string() && !type[2].get<std::string>().empty())
			key += '*';

		if (type[3].is_array() && !type[3].empty())
		{
			key += '<';

			for (size_t index = 0; index < type[3].size(); index++)
				key += (index ? "," : "") + ReferenceTypeKey(type[3][index]);

			key += '>';
		}

		return key;
	}

	int64_t IntegerAt(const nlohmann::json& values, const size_t index)
	{
		return index < values.size() && values[index].is_number_integer() ? values[index].get<int64_t>() : 0;
	}

	std::expected<nlohmann::json, std::string> ReadJson(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);

		if (!file)
			return std::unexpected("Couldn't read " + path.string());

		auto document = nlohmann::json::parse(file, nullptr, false);

		if (document.is_discarded() || !document.contains("data") || !document["data"].is_array())
			return std::unexpected(path.string() + " isn't a Dumpspace file");

		return document;
	}

	void AddMembers(const nlohmann::json& document, Reference& reference)
	{
		for (const auto& entry : document["data"])
		{
			for (const auto& [typeName, fields] : entry.items())
			{
				std::vector<std::pair<int64_t, ReferenceMember>> orderedMembers;

				for (const auto& field : fields)
				{
					for (const auto& [memberName, value] : field.items())
					{
						if (memberName.starts_with("__") || !value.is_array() || value.size() < 4)
							continue;

						const bool isBit = value.size() >= 5;
						const auto type = isBit ? std::string("bool") : ReferenceTypeKey(value[0]);
						const int64_t order = IntegerAt(value, 1) * 8 + (isBit ? IntegerAt(value, 4) : 0);

						orderedMembers.emplace_back(order, ReferenceMember{ memberName, type, IntegerAt(value, 2) * std::max<int64_t>(IntegerAt(value, 3), 1) });
						reference.names.insert(memberName);
					}
				}

				std::ranges::stable_sort(orderedMembers, {}, &std::pair<int64_t, ReferenceMember>::first);

				auto& members = reference.types[typeName].members;

				for (auto& [order, member] : orderedMembers)
					members.push_back(std::move(member));
			}
		}
	}

	void AddFunctions(const nlohmann::json& document, Reference& reference)
	{
		for (const auto& entry : document["data"])
		{
			for (const auto& [typeName, functions] : entry.items())
			{
				for (const auto& function : functions)
				{
					for (const auto& [functionName, value] : function.items())
					{
						if (!value.is_array() || value.size() < 2 || !value[1].is_array())
							continue;

						ReferenceFunction referenceFunction;
						referenceFunction.name = functionName;
						referenceFunction.signature = ReferenceTypeKey(value[0]) + "(";

						for (const auto& parameter : value[1])
						{
							if (!parameter.is_array() || parameter.size() < 3 || !parameter[2].is_string())
								continue;

							referenceFunction.signature += ReferenceTypeKey(parameter[0]) + ",";
							referenceFunction.parameterNames.push_back(parameter[2].get<std::string>());
							reference.names.insert(parameter[2].get<std::string>());
						}

						referenceFunction.signature += ")";
						reference.names.insert(functionName);
						reference.types[typeName].functions.push_back(std::move(referenceFunction));
					}
				}
			}
		}
	}

	std::expected<Reference, std::string> LoadReference(const std::filesystem::path& directory)
	{
		std::error_code errorCode;

		const auto dumpspaceDirectory = std::filesystem::exists(directory / "ClassesInfo.json", errorCode) ? directory : directory / "Dumpspace";

		Reference reference;

		for (const auto* fileName : { "ClassesInfo.json", "StructsInfo.json" })
		{
			const auto document = ReadJson(dumpspaceDirectory / fileName);
			if (!document)
				return std::unexpected(document.error());

			AddMembers(*document, reference);
		}

		const auto functions = ReadJson(dumpspaceDirectory / "FunctionsInfo.json");
		if (!functions)
			return std::unexpected(functions.error());

		AddFunctions(*functions, reference);

		return reference;
	}

	PoolNames CollectPoolNames(const std::unordered_map<uint32_t, std::string>& resolvedNames)
	{
		PoolNames poolNames;

		for (const auto& name : resolvedNames | std::views::values)
		{
			poolNames.names.insert(name);

			const auto [entry, inserted] = poolNames.bySanitizedName.try_emplace(Reflection::MakeValidIdentifier(name), name);

			if (!inserted && entry->second != name)
				entry->second.clear();
		}

		return poolNames;
	}

	bool IsIdentifier(const std::string& name)
	{
		if (name.empty() || !(std::isalpha(static_cast<unsigned char>(name.front())) || name.front() == '_'))
			return false;

		return std::ranges::all_of(name, [](const unsigned char character) { return std::isalnum(character) || character == '_'; });
	}

	std::string NumberSuffix(const std::string& name)
	{
		const auto separator = name.rfind('_');

		if (separator == std::string::npos || separator + 1 == name.size())
			return {};

		const bool digitsOnly = std::ranges::all_of(name.substr(separator + 1), [](const unsigned char character) { return std::isdigit(character) != 0; });

		return digitsOnly ? name.substr(separator) : std::string();
	}

	class Matcher
	{
	public:
		Matcher(const Reference& reference, const PoolNames& poolNames, const NameMap& knownNames) : reference(reference), poolNames(poolNames), knownNames(knownNames) {}

		void Run(const Reflection::Database& database)
		{
			for (int round = 0; round < matchingRounds; round++)
			{
				votes.clear();

				for (const auto& package : database.Packages())
				{
					for (const auto& structure : package.structs)
						MatchStruct(structure);

					for (const auto& structure : package.classes)
						MatchStruct(structure);
				}

				auto resolved = ResolveVotes();

				if (resolved == current)
					break;

				current = std::move(resolved);
			}
		}

		[[nodiscard]] const NameMap& Current() const { return current; }

		[[nodiscard]] int MatchedTypes() const { return static_cast<int>(matchedTypes.size()); }

	private:
		[[nodiscard]] std::optional<std::string> PoolName(const std::string& displayedName, const bool sanitized) const
		{
			if (!sanitized)
				return poolNames.names.contains(displayedName) ? std::optional(displayedName) : std::nullopt;

			const auto found = poolNames.bySanitizedName.find(displayedName);

			if (found == poolNames.bySanitizedName.end() || found->second.empty())
				return std::nullopt;

			return found->second;
		}

		[[nodiscard]] std::optional<std::pair<std::string, std::string>> PoolPair(const std::string& displayedName, const std::string& realName, const bool sanitized) const
		{
			if (const auto poolName = PoolName(displayedName, sanitized))
				return std::pair(*poolName, realName);

			const auto suffix = NumberSuffix(displayedName);

			if (suffix.empty() || !realName.ends_with(suffix) || realName.size() == suffix.size())
				return std::nullopt;

			const auto poolName = PoolName(displayedName.substr(0, displayedName.size() - suffix.size()), sanitized);

			if (!poolName)
				return std::nullopt;

			return std::pair(*poolName, realName.substr(0, realName.size() - suffix.size()));
		}

		[[nodiscard]] std::string MappedName(const std::string& displayedName, const bool sanitized) const
		{
			const auto poolName = PoolName(displayedName, sanitized);
			if (!poolName)
				return displayedName;

			const auto mapped = current.find(*poolName);
			if (mapped == current.end())
				return displayedName;

			return sanitized ? Reflection::MakeValidIdentifier(mapped->second) : mapped->second;
		}

		void Vote(const std::string& displayedName, const std::string& realName, const bool sanitized)
		{
			if (displayedName == realName)
				return;

			const auto pair = PoolPair(displayedName, realName, sanitized);

			if (!pair || pair->first == pair->second || IsIdentifier(pair->first) || reference.names.contains(pair->first) || knownNames.contains(pair->first))
				return;

			votes[pair->first][pair->second]++;
		}

		[[nodiscard]] NameMap ResolveVotes() const
		{
			struct Claim
			{
				std::string poolName;
				std::string realName;
				int votes = 0;
				bool tied = false;
			};

			std::unordered_map<std::string, Claim> claims;

			for (const auto& [poolName, candidates] : votes)
			{
				const auto best = std::ranges::max_element(candidates, {}, &std::pair<const std::string, int>::second);

				const bool contested =
					std::ranges::any_of(candidates, [&](const auto& candidate) { return candidate.first != best->first && candidate.second == best->second && !TextHelpers::EqualsIgnoreCase(candidate.first, best->first); });

				if (contested)
					continue;

				auto [claim, inserted] = claims.try_emplace(TextHelpers::Lowercase(best->first), Claim{ poolName, best->first, best->second });

				if (inserted || best->second < claim->second.votes)
					continue;

				claim->second.tied = best->second == claim->second.votes;

				if (best->second > claim->second.votes)
					claim->second = Claim{ poolName, best->first, best->second };
			}

			NameMap resolved;

			for (const auto& claim : claims | std::views::values)
			{
				if (!claim.tied)
					resolved.emplace(claim.poolName, claim.realName);
			}

			return resolved;
		}

		void MatchStruct(const Reflection::Struct& structure)
		{
			const auto found = reference.types.find(structure.cppName);
			if (found == reference.types.end())
				return;

			matchedTypes.insert(structure.cppName);

			MatchMembers(structure, found->second.members);
			MatchFunctions(structure, found->second.functions);
		}

		void MatchMembers(const Reflection::Struct& structure, const std::vector<ReferenceMember>& referenceMembers)
		{
			const bool hasDeclarationOrder = std::ranges::any_of(structure.definedMembers, [](const Reflection::Member& member) { return member.declarationIndex >= 0; });

			std::vector<const Reflection::Member*> members;

			for (const auto& member : structure.definedMembers)
			{
				if (!member.missed && (!hasDeclarationOrder || member.declarationIndex >= 0))
					members.push_back(&member);
			}

			if (hasDeclarationOrder)
				std::ranges::sort(members, {}, &Reflection::Member::declarationIndex);

			std::vector<std::string> mappedNames;
			std::vector<std::string> typeKeys;

			for (const auto* member : members)
			{
				mappedNames.push_back(MappedName(member->name, true));
				typeKeys.push_back(member->isBit ? std::string("bool") : TypeKey(member->type));
			}

			const auto score = [&](const size_t memberIndex, const size_t referenceIndex)
			{
				const auto& referenceMember = referenceMembers[referenceIndex];
				const auto& mappedName = mappedNames[memberIndex];

				if (mappedName == referenceMember.name)
					return anchorScore;

				if (reference.names.contains(mappedName))
					return 0;

				if (typeKeys[memberIndex] == referenceMember.type)
					return typeScore;

				return members[memberIndex]->size == referenceMember.size && referenceMember.size > 0 ? sizeScore : 0;
			};

			for (const auto& [memberIndex, referenceIndex] : Align(members.size(), referenceMembers.size(), score))
				Vote(members[memberIndex]->name, referenceMembers[referenceIndex].name, true);
		}

		void MatchFunctions(const Reflection::Struct& structure, const std::vector<ReferenceFunction>& referenceFunctions)
		{
			std::vector<const ReferenceFunction*> orderedReference;

			for (const auto& referenceFunction : referenceFunctions)
			{
				if (!referenceFunction.name.ends_with(luaCopySuffix))
					orderedReference.push_back(&referenceFunction);
			}

			std::ranges::stable_sort(orderedReference, std::ranges::greater{}, [](const ReferenceFunction* referenceFunction) { return TextHelpers::Lowercase(referenceFunction->name); });

			std::vector<const Reflection::Function*> functions;
			std::vector<std::string> mappedNames;
			std::vector<std::string> signatures;

			for (const auto& function : structure.functions)
			{
				if (function.cppName.ends_with(luaCopySuffix))
					continue;

				functions.push_back(&function);
				mappedNames.push_back(MappedName(function.cppName, false));
				signatures.push_back(Signature(function));
			}

			const auto score = [&](const size_t functionIndex, const size_t referenceIndex)
			{
				const auto& referenceFunction = *orderedReference[referenceIndex];
				const auto& mappedName = mappedNames[functionIndex];

				if (mappedName == referenceFunction.name)
					return anchorScore;

				if (reference.names.contains(mappedName))
					return 0;

				if (signatures[functionIndex] == referenceFunction.signature)
					return typeScore;

				return functions[functionIndex]->parameters.size() == referenceFunction.parameterNames.size() ? sizeScore : 0;
			};

			for (const auto& [functionIndex, referenceIndex] : Align(functions.size(), orderedReference.size(), score))
			{
				const auto& function = *functions[functionIndex];
				const auto& referenceFunction = *orderedReference[referenceIndex];

				Vote(function.cppName, referenceFunction.name, false);
				VoteParameters(function, referenceFunction);
			}
		}

		void VoteParameters(const Reflection::Function& function, const ReferenceFunction& referenceFunction)
		{
			if (function.parameters.size() != referenceFunction.parameterNames.size())
				return;

			for (size_t index = 0; index < function.parameters.size(); index++)
				Vote(function.parameters[index].name, referenceFunction.parameterNames[index], false);
		}

		[[nodiscard]] static std::string Signature(const Reflection::Function& function)
		{
			std::string signature = TypeKey(function.returnType) + "(";

			for (const auto& parameter : function.parameters)
				signature += TypeKey(parameter.type) + ",";

			return signature + ")";
		}

		template <typename Score>
		[[nodiscard]] static std::vector<std::pair<size_t, size_t>> Align(const size_t memberCount, const size_t referenceCount, const Score& score)
		{
			const size_t width = referenceCount + 1;
			std::vector<int> best((memberCount + 1) * width, 0);

			for (size_t memberIndex = 1; memberIndex <= memberCount; memberIndex++)
			{
				for (size_t referenceIndex = 1; referenceIndex <= referenceCount; referenceIndex++)
				{
					int value = std::max(best[(memberIndex - 1) * width + referenceIndex], best[memberIndex * width + referenceIndex - 1]);

					if (const int pairScore = score(memberIndex - 1, referenceIndex - 1); pairScore > 0)
						value = std::max(value, best[(memberIndex - 1) * width + referenceIndex - 1] + pairScore);

					best[memberIndex * width + referenceIndex] = value;
				}
			}

			std::vector<std::pair<size_t, size_t>> pairs;

			size_t memberIndex = memberCount;
			size_t referenceIndex = referenceCount;

			while (memberIndex > 0 && referenceIndex > 0)
			{
				const int value = best[memberIndex * width + referenceIndex];
				const int pairScore = score(memberIndex - 1, referenceIndex - 1);

				if (pairScore > 0 && value == best[(memberIndex - 1) * width + referenceIndex - 1] + pairScore)
				{
					pairs.emplace_back(memberIndex - 1, referenceIndex - 1);
					memberIndex--;
					referenceIndex--;
				}
				else if (value == best[(memberIndex - 1) * width + referenceIndex])
				{
					memberIndex--;
				}
				else
				{
					referenceIndex--;
				}
			}

			return pairs;
		}

		const Reference& reference;
		const PoolNames& poolNames;
		const NameMap& knownNames;
		NameMap current;
		Votes votes;
		std::unordered_set<std::string> matchedTypes;
	};

	int AddSuffixedNames(NameMap& names, const PoolNames& poolNames)
	{
		NameMap suffixedNames;

		for (const auto& poolName : poolNames.names)
		{
			if (names.contains(poolName) || IsIdentifier(poolName))
				continue;

			for (auto separator = poolName.find('_', 1); separator != std::string::npos; separator = poolName.find('_', separator + 1))
			{
				const auto prefix = names.find(poolName.substr(0, separator));
				if (prefix == names.end())
					continue;

				suffixedNames.emplace(poolName, prefix->second + poolName.substr(separator));
				break;
			}
		}

		const int added = static_cast<int>(suffixedNames.size());

		names.merge(suffixedNames);

		return added;
	}
}

std::expected<NameMatching::Result, std::string> NameMatching::Match(
	const Reflection::Database& database, const std::filesystem::path& referenceDirectory, const std::unordered_map<uint32_t, std::string>& resolvedNames, const NameMap& knownNames)
{
	const auto reference = LoadReference(referenceDirectory);
	if (!reference)
		return std::unexpected(reference.error());

	const auto poolNames = CollectPoolNames(resolvedNames);

	Matcher matcher(*reference, poolNames, knownNames);
	matcher.Run(database);

	Result result;
	result.names = knownNames;
	result.matchedTypes = matcher.MatchedTypes();

	for (const auto& [poolName, realName] : matcher.Current())
	{
		if (result.names.insert_or_assign(poolName, realName).second)
			result.newNames++;
	}

	result.newNames += AddSuffixedNames(result.names, poolNames);

	return result;
}
