#include "Script/LuaCompletion.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Export/Identifier.hpp"
#include "Core/Engine/Decryption.hpp"
#include "Core/Layout/MemberOffsets.hpp"
#include "Script/GameTypes.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace
{
	using GameTypes::ValueKind;
	using LuaCompletion::Suggestion;
	using LuaCompletion::Suggestions;

	enum class TokenKind
	{
		Name,
		String,
		Symbol,
		Annotation,
	};

	struct Token
	{
		TokenKind kind = TokenKind::Symbol;
		std::string_view text;
		size_t start = 0;
		bool isOpen = false;
	};

	struct Type
	{
		GameTypes::Field field;
		const Reflection::Enum* enumeration = nullptr;

		[[nodiscard]] bool IsKnown() const { return field.kind != ValueKind::Nil || enumeration; }
	};

	const std::set<std::string_view> keywords{
		"and",
		"break",
		"do",
		"else",
		"elseif",
		"end",
		"false",
		"for",
		"function",
		"goto",
		"if",
		"in",
		"local",
		"nil",
		"not",
		"or",
		"repeat",
		"return",
		"then",
		"true",
		"until",
		"while",
	};

	bool IsNameCharacter(const char character)
	{
		return std::isalnum(static_cast<unsigned char>(character)) || character == '_';
	}

	class Tokenizer
	{
	public:
		explicit Tokenizer(const std::string_view source) : source(source) {}

		[[nodiscard]] std::vector<Token> Run()
		{
			while (position < source.size())
				ReadToken();

			return std::move(tokens);
		}

		[[nodiscard]] bool EndsInComment() const { return endsInComment; }

	private:
		void ReadToken()
		{
			const char character = source[position];

			if (std::isspace(static_cast<unsigned char>(character)))
			{
				position++;
				return;
			}

			if (source.substr(position, 2) == "--")
			{
				ReadComment();
				return;
			}

			if (const auto end = LongBracketEnd(position))
			{
				Add(TokenKind::String, *end, false);
				return;
			}

			if (character == '"' || character == '\'')
			{
				ReadString();
				return;
			}

			if (IsNameCharacter(character))
			{
				size_t end = position;

				while (end < source.size() && IsNameCharacter(source[end]))
					end++;

				Add(std::isdigit(static_cast<unsigned char>(character)) ? TokenKind::Symbol : TokenKind::Name, end, false);
				return;
			}

			const bool isDouble = source.substr(position, 2) == ".." || source.substr(position, 2) == "==" || source.substr(position, 2) == "~=" || source.substr(position, 2) == "<=" || source.substr(position, 2) == ">=";

			Add(TokenKind::Symbol, position + (isDouble ? 2 : 1), false);
		}

		void ReadComment()
		{
			const auto blockEnd = LongBracketEnd(position + 2);
			const size_t lineEnd = std::min(source.find('\n', position), source.size());
			const size_t end = blockEnd.value_or(lineEnd);

			endsInComment = end == source.size() && (!blockEnd || !source.ends_with(']'));

			if (source.substr(position, 4) == "---@")
				tokens.push_back({ TokenKind::Annotation, source.substr(position + 4, end - position - 4), position });

			position = end;
		}

		void ReadString()
		{
			const char quote = source[position];
			size_t end = position + 1;

			while (end < source.size() && source[end] != quote && source[end] != '\n')
				end += source[end] == '\\' ? 2 : 1;

			const bool isClosed = end < source.size() && source[end] == quote;

			Add(TokenKind::String, std::min(isClosed ? end + 1 : end, source.size()), !isClosed);
		}

		[[nodiscard]] std::optional<size_t> LongBracketEnd(const size_t start) const
		{
			if (start >= source.size() || source[start] != '[')
				return std::nullopt;

			const size_t second = std::min(source.find_first_not_of('=', start + 1), source.size());

			if (second >= source.size() || source[second] != '[')
				return std::nullopt;

			const auto closing = "]" + std::string(second - start - 1, '=') + "]";
			const size_t found = source.find(closing, second);

			return found == std::string_view::npos ? source.size() : found + closing.size();
		}

		void Add(const TokenKind kind, const size_t end, const bool isOpen)
		{
			tokens.push_back({ kind, source.substr(position, end - position), position, isOpen });
			position = end;
		}

		std::string_view source;
		size_t position = 0;
		bool endsInComment = false;
		std::vector<Token> tokens;
	};

	class Inference
	{
	public:
		Inference(std::vector<Token> tokens, const Reflection::Database* database) : tokens(std::move(tokens)), database(database)
		{
			const size_t end = this->tokens.size();

			for (size_t index = 0; index < end; index++)
				index = std::max(index, ReadStatement(index));
		}

		[[nodiscard]] Type TypeBefore(const size_t end) const
		{
			size_t position = ExpressionStart(end);

			return ReadSuffixed(position, end);
		}

		[[nodiscard]] const std::map<std::string, Type, std::less<>>& Variables() const { return variables; }

		[[nodiscard]] const std::set<std::string, std::less<>>& Functions() const { return functions; }

	private:
		[[nodiscard]] bool Is(const size_t index, const std::string_view text) const { return index < tokens.size() && tokens[index].kind != TokenKind::String && tokens[index].kind != TokenKind::Annotation && tokens[index].text == text; }

		[[nodiscard]] bool IsName(const size_t index) const { return index < tokens.size() && tokens[index].kind == TokenKind::Name && !keywords.contains(tokens[index].text); }

		size_t ReadStatement(const size_t index)
		{
			if (tokens[index].kind == TokenKind::Annotation)
			{
				ReadAnnotation(index);
				return index;
			}

			if (Is(index, "function"))
				return ReadFunction(index);

			if (Is(index, "for"))
				return ReadLoop(index);

			const bool isLocal = Is(index, "local");
			const size_t name = isLocal ? index + 1 : index;

			if (!IsName(name) || (!isLocal && index > 0 && (Is(index - 1, ".") || Is(index - 1, ":") || Is(index - 1, "local"))))
				return index;

			const std::string variable(tokens[name].text);

			if (Is(name + 1, "="))
			{
				const auto type = annotatedType.IsKnown() ? annotatedType : ReadExpression(name + 2);

				variables[variable] = type;
				annotatedType = {};
				return name + 1;
			}

			if (!isLocal)
				return index;

			variables[variable] = annotatedType;
			annotatedType = {};

			for (size_t next = name + 1; Is(next, ",") && IsName(next + 1); next += 2)
				variables[std::string(tokens[next + 1].text)] = {};

			return name;
		}

		void ReadAnnotation(const size_t index)
		{
			const auto [tag, rest] = SplitWord(tokens[index].text);
			const auto [first, afterFirst] = SplitWord(rest);

			if (tag == "param")
				parameterTypes[std::string(first)] = NamedType(SplitWord(afterFirst).first);
			else if (tag == "type")
				annotatedType = NamedType(first);
			else if (tag == "return")
				returnType = NamedType(first);
		}

		size_t ReadFunction(const size_t index)
		{
			size_t position = index + 1;

			if (IsName(position) && Is(position + 1, "("))
			{
				const std::string name(tokens[position].text);

				functions.insert(name);
				returnTypes[name] = returnType;
				position++;
			}

			returnType = {};

			if (Is(position, "("))
			{
				for (position++; position < tokens.size() && !Is(position, ")"); position++)
				{
					if (!IsName(position))
						continue;

					const std::string name(tokens[position].text);
					const auto annotated = parameterTypes.find(name);

					variables[name] = annotated != parameterTypes.end() ? annotated->second : Type{};
				}
			}

			parameterTypes.clear();

			return std::min(position, tokens.size() - 1);
		}

		size_t ReadLoop(const size_t index)
		{
			std::vector<std::string> names;
			size_t position = index + 1;

			while (IsName(position))
			{
				names.emplace_back(tokens[position].text);
				variables[names.back()] = {};
				position++;

				if (!Is(position, ","))
					break;

				position++;
			}

			const bool isArrayLoop = Is(position, "in") && (Is(position + 1, "ipairs") || Is(position + 1, "pairs")) && Is(position + 2, "(");

			if (isArrayLoop && names.size() == 2)
				variables[names[1]] = ElementOf(ReadExpression(position + 3));

			return position > index ? position - 1 : index;
		}

		[[nodiscard]] Type ReadExpression(size_t position) const
		{
			auto type = ReadSuffixed(position, tokens.size());

			while (Is(position, "and") || Is(position, "or"))
			{
				const bool isAnd = Is(position, "and");

				position++;

				const auto right = ReadSuffixed(position, tokens.size());

				if (isAnd || !type.IsKnown())
					type = right;
			}

			static constexpr std::string_view operators = "+-*/%^<>&|~";
			const bool isCalculation = position < tokens.size() && tokens[position].kind == TokenKind::Symbol && (operators.contains(tokens[position].text.front()) || tokens[position].text == ".." || tokens[position].text == "==");

			return isCalculation ? Type{} : type;
		}

		[[nodiscard]] Type ReadSuffixed(size_t& position, const size_t end) const
		{
			auto type = ReadPrimary(position, end);

			while (position < end)
			{
				if (Is(position, ".") && IsName(position + 1) && position + 1 < end)
				{
					type = MemberOf(type, tokens[position + 1].text);
					position += 2;
				}
				else if (Is(position, ":") && IsName(position + 1) && Is(position + 2, "("))
				{
					type = MethodResult(type, tokens[position + 1].text, position + 3);
					position = Closing(position + 2, end) + 1;
				}
				else if (Is(position, "["))
				{
					type = ElementOf(type);
					position = Closing(position, end) + 1;
				}
				else if (Is(position, "("))
				{
					type = {};
					position = Closing(position, end) + 1;
				}
				else
				{
					break;
				}
			}

			return type;
		}

		[[nodiscard]] Type ReadPrimary(size_t& position, const size_t end) const
		{
			if (position >= end)
				return {};

			if (Is(position, "("))
			{
				const auto type = ReadExpression(position + 1);

				position = Closing(position, end) + 1;
				return type;
			}

			if (!IsName(position))
			{
				position++;
				return {};
			}

			const auto name = tokens[position].text;
			const bool isCall = Is(position + 1, "(");

			if (isCall && !variables.contains(name))
			{
				const size_t argument = position + 2;

				position = Closing(position + 1, end) + 1;

				return CallResult(name, argument, position);
			}

			position++;

			if (const auto found = variables.find(name); found != variables.end())
				return found->second;

			return { {}, database ? GameTypes::FindEnum(*database, name) : nullptr };
		}

		[[nodiscard]] Type CallResult(const std::string_view name, const size_t argument, const size_t end) const
		{
			if (name == "GetWorld")
				return ObjectType("UWorld");

			if (name == "FindObject")
			{
				for (size_t index = argument; index < end; index++)
				{
					if (Is(index, ",") && index + 1 < tokens.size() && tokens[index + 1].kind == TokenKind::String)
						return ObjectType(StringText(index + 1));
				}

				return ObjectType("UObject");
			}

			const auto found = returnTypes.find(name);

			return found != returnTypes.end() ? found->second : Type{};
		}

		[[nodiscard]] Type MethodResult(const Type& type, const std::string_view method, const size_t argument) const
		{
			const bool changesClass = method == "Cast" || method == "As";

			if (type.field.kind != ValueKind::Object || !changesClass || argument >= tokens.size() || tokens[argument].kind != TokenKind::String)
				return {};

			return ObjectType(StringText(argument));
		}

		[[nodiscard]] Type MemberOf(const Type& type, const std::string_view name) const
		{
			if (!database || !type.field.structure)
				return {};

			const auto member = GameTypes::FindMember(*database, *type.field.structure, name);

			return member ? Type{ member->field } : Type{};
		}

		[[nodiscard]] Type ElementOf(const Type& type) const
		{
			if (!database || type.field.kind != ValueKind::Array)
				return {};

			const auto element = GameTypes::ArrayElement(*database, type.field);

			return element ? Type{ *element } : Type{};
		}

		[[nodiscard]] Type ObjectType(const std::string_view name) const
		{
			const auto* structure = database ? GameTypes::FindStruct(*database, name) : nullptr;
			if (!structure)
				return {};

			return { { .kind = ValueKind::Object, .structure = structure } };
		}

		[[nodiscard]] Type NamedType(const std::string_view name) const
		{
			if (name == "string")
				return { { .kind = ValueKind::String } };

			auto type = ObjectType(name);

			if (type.field.structure && name.starts_with('F'))
				type.field.kind = ValueKind::Struct;

			return type;
		}

		[[nodiscard]] std::string_view StringText(const size_t index) const
		{
			const auto text = tokens[index].text;

			return text.size() >= 2 ? text.substr(1, text.size() - 2) : std::string_view();
		}

		[[nodiscard]] static std::pair<std::string_view, std::string_view> SplitWord(std::string_view text)
		{
			text.remove_prefix(std::min(text.find_first_not_of(' '), text.size()));

			const size_t end = std::min(text.find_first_of(" \r"), text.size());

			return { text.substr(0, end), text.substr(end) };
		}

		[[nodiscard]] size_t Closing(const size_t opening, const size_t end) const
		{
			int depth = 0;

			for (size_t index = opening; index < end; index++)
			{
				if (Is(index, "(") || Is(index, "[") || Is(index, "{"))
					depth++;
				else if ((Is(index, ")") || Is(index, "]") || Is(index, "}")) && --depth == 0)
					return index;
			}

			return end;
		}

		[[nodiscard]] size_t ExpressionStart(const size_t end) const
		{
			size_t position = end;

			while (position > 0)
			{
				while (position > 0 && (Is(position - 1, ")") || Is(position - 1, "]")))
				{
					int depth = 0;

					do
					{
						position--;

						if (Is(position, ")") || Is(position, "]"))
							depth++;
						else if (Is(position, "(") || Is(position, "["))
							depth--;
					} while (position > 0 && depth > 0);
				}

				if (position == 0 || !IsName(position - 1))
					break;

				position--;

				if (position == 0 || !(Is(position - 1, ".") || Is(position - 1, ":")))
					break;

				position--;
			}

			return position;
		}

		std::vector<Token> tokens;
		const Reflection::Database* database = nullptr;
		std::map<std::string, Type, std::less<>> variables;
		std::map<std::string, Type, std::less<>> parameterTypes;
		std::map<std::string, Type, std::less<>> returnTypes;
		std::set<std::string, std::less<>> functions;
		Type annotatedType;
		Type returnType;
	};

	void AddMembers(std::vector<Suggestion>& entries, const Reflection::Database& database, const Reflection::Struct& structure)
	{
		std::vector<const Reflection::Struct*> owners{ &structure };
		owners.insert(owners.end(), structure.supers.begin(), structure.supers.end());

		std::vector<Suggestion> unusable;

		for (const auto* owner : owners)
		{
			for (const auto& member : owner->definedMembers)
			{
				if (member.missed)
					continue;

				const bool isUsable = member.arrayDim <= 1 && GameTypes::Classify(database, member.type, member.size, member.isBit, member.bitOffset).has_value();
				auto detail = member.type.ToCpp(false);

				if (!isUsable)
					detail += ", not usable in scripts";

				(isUsable ? entries : unusable).push_back({ Identifier::Sanitize(member.name), std::move(detail), GameTypes::CppName(*owner) });
			}
		}

		std::ranges::move(unusable, std::back_inserter(entries));
	}

	void AddMethods(std::vector<Suggestion>& entries, const ValueKind kind)
	{
		if (kind == ValueKind::Object)
		{
			entries.push_back({ "GetName", "string", "", "()" });
			entries.push_back({ "GetPathName", "string", "", "()" });
			entries.push_back({ "IsA", "boolean", "", "(className)" });
			entries.push_back({ "Cast", "object, or nil if it isn't one", "", "(className)" });
			entries.push_back({ "As", "object, not checked", "", "(className)" });
		}

		if (kind == ValueKind::Object || kind == ValueKind::Struct)
			entries.push_back({ "Address", "integer", "", "()" });
	}

	void AddEnumValues(std::vector<Suggestion>& entries, const Reflection::Enum& enumeration)
	{
		const auto prefix = Identifier::Sanitize(enumeration.cppName) + "__";

		for (const auto& [memberName, value] : enumeration.members)
		{
			auto name = Identifier::Sanitize(memberName);

			if (EngineName::StartsWith(name, prefix))
				name.erase(0, prefix.size());

			entries.push_back({ std::move(name), std::to_string(value), enumeration.cppName });
		}
	}

	bool ContainsFolded(const std::string_view text, const std::string_view part)
	{
		return std::ranges::search(text, part, [](const char left, const char right) { return EngineName::Fold(left) == EngineName::Fold(right); }).begin() != text.end() || part.empty();
	}

	void AddClasses(std::vector<Suggestion>& entries, const Reflection::Database& database, const std::string_view typed)
	{
		for (const auto& package : database.Packages())
		{
			for (const auto& structure : package.classes)
			{
				auto name = GameTypes::CppName(structure);

				if (ContainsFolded(name, typed))
					entries.push_back({ std::move(name), "", package.packageName });
			}
		}
	}

	void AddEnums(std::vector<Suggestion>& entries, const Reflection::Database& database, const std::string_view typed)
	{
		for (const auto& package : database.Packages())
		{
			for (const auto& enumeration : package.enums)
			{
				auto name = Identifier::Sanitize(enumeration.cppName);

				if (EngineName::StartsWith(name, typed))
					entries.push_back({ std::move(name), "enum", package.packageName });
			}
		}
	}

	void AddHooks(std::vector<Suggestion>& entries, const std::string_view table)
	{
		if (table == "Find")
		{
			for (const auto name : Decryption::findHookNames)
				entries.push_back({ std::string(name), "function()", "address" });

			return;
		}

		for (const auto name : Decryption::pointNames)
			entries.push_back({ std::string(name), "function(value, address)" });

		entries.push_back({ std::string(Decryption::nameEntryHook), "function(bytes, index)" });
		entries.push_back({ std::string(Decryption::resolveHookName), "function(index)" });
		entries.push_back({ std::string(Decryption::characterHookName), "function(character, position, length, wide)" });

		for (const auto name : Decryption::objectHookNames)
			entries.push_back({ std::string(name), "function(value, address)" });

		MemberOffsets offsets;
		offsets.ForEach([&entries](const std::string_view className, const std::string_view memberName, int&) { entries.push_back({ std::string(className) + "." + std::string(memberName), "function(value, address)" }); });
	}

	Suggestions InString(const std::vector<Token>& tokens, const std::string_view source, const Reflection::Database* database, const bool isDecryption)
	{
		const auto textAt = [&tokens](const size_t fromEnd) { return tokens.size() > fromEnd ? tokens[tokens.size() - 1 - fromEnd].text : std::string_view(); };

		Suggestions suggestions{ .start = tokens.back().start + 1 };
		const auto typed = source.substr(suggestions.start);

		if (isDecryption && textAt(1) == "[" && (textAt(2) == "Decrypt" || textAt(2) == "Find"))
		{
			AddHooks(suggestions.entries, textAt(2));
			return suggestions;
		}

		if (!database)
			return suggestions;

		const auto method = textAt(2);
		const bool isMethod = textAt(1) == "(" && textAt(3) == ":" && (method == "IsA" || method == "Cast" || method == "As");
		const bool isFindObject = textAt(1) == "," && tokens.size() > 4 && textAt(3) == "(" && textAt(4) == "FindObject";

		if (isMethod || isFindObject)
			AddClasses(suggestions.entries, *database, typed);

		return suggestions;
	}
}

LuaCompletion::Suggestions LuaCompletion::Find(const std::string_view source, const size_t cursor, const Reflection::Database* database, const bool isDecryption)
{
	const auto before = source.substr(0, cursor);

	Tokenizer tokenizer(before);
	auto tokens = tokenizer.Run();

	Suggestions suggestions{ .start = cursor };

	if (tokenizer.EndsInComment())
		return suggestions;

	if (!tokens.empty() && tokens.back().isOpen)
		return InString(tokens, before, database, isDecryption);

	const bool hasTyped = !before.empty() && IsNameCharacter(before.back());

	if (hasTyped)
	{
		if (tokens.back().kind != TokenKind::Name)
			return suggestions;

		suggestions.start = tokens.back().start;
		tokens.pop_back();
	}

	const auto typed = before.substr(suggestions.start);
	const auto last = !tokens.empty() && tokens.back().kind == TokenKind::Symbol ? tokens.back().text : std::string_view();
	const auto previousWord = !tokens.empty() && tokens.back().kind == TokenKind::Name ? tokens.back().text : std::string_view();

	if (previousWord == "local" || previousWord == "function" || previousWord == "for" || previousWord == "goto")
		return suggestions;

	suggestions.canUseLibrary = true;

	const size_t expressionEnd = tokens.empty() ? 0 : tokens.size() - 1;
	const Inference inference(std::move(tokens), database);

	if (last == "." || last == ":")
	{
		const auto type = inference.TypeBefore(expressionEnd);

		if (last == ":")
			AddMethods(suggestions.entries, type.field.kind);
		else if (type.enumeration)
			AddEnumValues(suggestions.entries, *type.enumeration);
		else if (database && type.field.structure && type.field.kind != ValueKind::Array)
			AddMembers(suggestions.entries, *database, *type.field.structure);

		return suggestions;
	}

	for (const auto& [name, type] : inference.Variables())
		suggestions.entries.push_back({ name, type.field.structure ? GameTypes::CppName(*type.field.structure) : "variable" });

	for (const auto& name : inference.Functions())
		suggestions.entries.push_back({ name, "function", "", "(...)" });

	if (database && !typed.empty())
		AddEnums(suggestions.entries, *database, typed);

	return suggestions;
}
