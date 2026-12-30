#include "Core/Lua/DecryptionTranslator.hpp"

#include "Core/Lua/DecryptionDialect.hpp"
#include "Core/Lua/LuaSyntax.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace DecryptionTranslator
{
	namespace
	{
		using namespace LuaSyntax;

		constexpr std::string_view decryptTableName = "Decrypt";

		constexpr std::string_view findTableName = "Find";

		constexpr std::string_view execTableName = "Exec";

		constexpr std::string_view defaultReturnMark = "\x01return\x01";

		constexpr int maximumPasses = 32;

		constexpr uint64_t formatLeft = 1;

		constexpr uint64_t formatZero = 2;

		constexpr uint64_t formatPlus = 4;

		constexpr uint64_t formatSpace = 8;

		constexpr uint64_t formatAlternate = 16;

		struct Inference
		{
			std::map<const void*, ValueType> learned;
			bool isStrict = false;
			bool hasChanged = false;
		};

		struct Value
		{
			std::string code;
			std::vector<ValueType> types;
			std::string presenceCode;
			bool isConstant = false;
			std::string literal;
			std::string place;
			std::string borrowed;

			[[nodiscard]] const std::string& Place() const { return place.empty() ? code : place; }

			[[nodiscard]] const ValueType& Single() const
			{
				static const ValueType nil(Type::Nil);

				return types.empty() ? nil : types.front();
			}
		};

		struct FunctionEntry
		{
			int64_t integerKey = 0;
			std::string textKey;
			std::string code;
		};

		struct Symbol
		{
			enum class Kind
			{
				Variable,
				Function,
				FunctionTable,
				Builtin,
				Module,
			};

			Kind kind = Kind::Variable;
			ValueType type = Type::Integer;
			std::string code;
			std::string builtin;
			std::vector<ValueType> returns;
			std::vector<ValueType> parameterTypes;
			std::vector<std::vector<const void*>> parameterKeys;
			std::vector<FunctionEntry> entries;
			ValueType keyType = Type::Integer;
			const void* learnKey = nullptr;
			std::string presence;
			bool returnsKnown = true;
			bool isConstant = false;
			bool isShared = false;
		};

		class TranslationError : public std::runtime_error
		{
		public:
			TranslationError(const int line, const std::string& message) : std::runtime_error(std::format("line {}: {}", line, message)) {}
		};

		bool HasUnknown(const ValueType& type)
		{
			return type.kind == Type::Unknown || std::ranges::any_of(type.parts, HasUnknown);
		}

		bool IsEmptyTable(const ValueType& type)
		{
			return type.kind == Type::Table && type.Key().kind == Type::Unknown && type.Element().kind == Type::Unknown;
		}

		bool MayBe(const ValueType& type, const Type kind)
		{
			return type.kind == kind || type.kind == Type::Unknown;
		}

		bool Compatible(const ValueType& left, const ValueType& right)
		{
			if (left.kind == Type::Unknown || right.kind == Type::Unknown)
				return true;

			if ((IsEmptyTable(left) && right.kind == Type::Record) || (IsEmptyTable(right) && left.kind == Type::Record))
				return true;

			if (left.kind != right.kind || left.fields != right.fields || left.parts.size() != right.parts.size())
				return false;

			for (size_t index = 0; index < left.parts.size(); index++)
			{
				if (!Compatible(left.parts[index], right.parts[index]))
					return false;
			}

			return true;
		}

		ValueType Merge(const ValueType& known, const ValueType& other)
		{
			if (known.kind == Type::Unknown)
				return other;

			if (other.kind == Type::Unknown)
				return known;

			if (IsEmptyTable(known) && other.kind == Type::Record)
				return other;

			if (known.kind != other.kind)
				return known;

			auto merged = known;

			if (known.kind == Type::Table)
			{
				merged.parts = { Merge(known.Key(), other.Key()), Merge(known.Element(), other.Element()) };
				return merged;
			}

			if (known.kind != Type::Record)
				return merged;

			for (size_t index = 0; index < other.fields.size(); index++)
			{
				const auto found = std::ranges::find(merged.fields, other.fields[index]);

				if (found == merged.fields.end())
				{
					merged.fields.push_back(other.fields[index]);
					merged.parts.push_back(other.parts[index]);
					continue;
				}

				auto& part = merged.parts[static_cast<size_t>(found - merged.fields.begin())];
				part = Merge(part, other.parts[index]);
			}

			return merged;
		}

		ValueType Concrete(const ValueType& type, const bool holdsText = false)
		{
			if (type.kind == Type::Unknown)
				return Type::Integer;

			auto concrete = type;

			if (type.kind == Type::Table)
			{
				concrete.parts = { Concrete(type.Key()), type.Element().kind == Type::Unknown && holdsText ? ValueType(Type::Text) : Concrete(type.Element()) };
				return concrete;
			}

			for (auto& part : concrete.parts)
				part = Concrete(part);

			return concrete;
		}

		ValueType RecordWith(const std::string& field, const ValueType& type)
		{
			ValueType record(Type::Record);
			record.fields = { field };
			record.parts = { type };

			return record;
		}

		std::string DescribeType(const ValueType& type)
		{
			switch (type.kind)
			{
			case Type::Integer: return "an integer";
			case Type::Boolean: return "a boolean";
			case Type::Text: return "a string";
			case Type::Nil: return "nil";
			case Type::Unknown: return "a value of unknown kind";
			case Type::Table:
				if (type.Element().kind == Type::Text)
					return "a table of strings";

				return type.Key().kind == Type::Text ? "a table with string keys" : "a table";

			case Type::Record:
			{
				std::string fields;

				for (const auto& field : type.fields)
					fields += (fields.empty() ? "" : ", ") + field;

				return std::format("a table with the fields {}", fields);
			}
			}

			return "nil";
		}

		std::string StripParentheses(const std::string& code)
		{
			if (code.size() < 2 || code.front() != '(' || code.back() != ')')
				return code;

			int depth = 0;

			for (size_t index = 0; index + 1 < code.size(); index++)
			{
				if (code[index] == '(')
					depth++;
				else if (code[index] == ')')
					depth--;

				if (depth == 0)
					return code;
			}

			return code.substr(1, code.size() - 2);
		}

		std::string Plain(const Value& value)
		{
			return value.literal.empty() ? StripParentheses(value.code) : value.literal;
		}

		std::string Operand(const Value& value, const Value& other)
		{
			return !value.literal.empty() && other.literal.empty() ? value.literal : value.code;
		}

		bool IsCompound(const StatementKind kind)
		{
			return kind == StatementKind::If || kind == StatementKind::While || kind == StatementKind::NumericFor || kind == StatementKind::GenericFor || kind == StatementKind::Do || kind == StatementKind::Function;
		}

		bool NeedsBlankLine(const Statement& previous, const Statement& current)
		{
			return IsCompound(previous.kind) || IsCompound(current.kind) || current.kind == StatementKind::Return || current.line > previous.line + 1;
		}

		using ExpressionPredicate = std::function<bool(const Expression&)>;

		bool AnyExpression(const Block& block, const ExpressionPredicate& matches);

		bool AnyExpression(const Expression& expression, const ExpressionPredicate& matches)
		{
			if (matches(expression))
				return true;

			if (expression.function && AnyExpression(expression.function->blocks.front(), matches))
				return true;

			const auto matchesOperand = [&matches](const auto& operand) { return operand && AnyExpression(*operand, matches); };

			return std::ranges::any_of(expression.operands, matchesOperand) || std::ranges::any_of(expression.keys, matchesOperand);
		}

		bool AnyExpression(const Block& block, const ExpressionPredicate& matches)
		{
			for (const auto& statement : block)
			{
				const auto matchesAny = [&matches](const auto& expressions) { return std::ranges::any_of(expressions, [&matches](const auto& expression) { return AnyExpression(*expression, matches); }); };

				if (matchesAny(statement->values) || matchesAny(statement->targets))
					return true;

				if (std::ranges::any_of(statement->blocks, [&matches](const Block& nested) { return AnyExpression(nested, matches); }))
					return true;
			}

			return false;
		}

		void VisitStatements(const Block& block, const std::function<void(const Statement&)>& visit)
		{
			for (const auto& statement : block)
			{
				visit(*statement);

				for (const auto& nested : statement->blocks)
					VisitStatements(nested, visit);

				for (const auto& value : statement->values)
				{
					AnyExpression(*value, [&visit](const Expression& expression)
					{
						if (expression.function)
							VisitStatements(expression.function->blocks.front(), visit);

						return false;
					});
				}
			}
		}

		bool IsName(const Expression& expression, const std::string& name)
		{
			return expression.kind == ExpressionKind::Name && expression.text == name;
		}

		bool UsesName(const Block& block, const std::string& name)
		{
			return AnyExpression(block, [&name](const Expression& expression) { return IsName(expression, name); });
		}

		bool EndsWithReturn(const Block& block)
		{
			if (block.empty())
				return false;

			const auto& last = *block.back();

			if (last.kind == StatementKind::Return)
				return true;

			if (last.kind != StatementKind::Call || last.values.empty() || last.values.front()->kind != ExpressionKind::Call)
				return false;

			const auto& callee = *last.values.front()->operands.front();

			return callee.kind == ExpressionKind::Name && callee.text == "error";
		}

		bool IsTableEntry(const Expression& target, const std::string_view tableName)
		{
			if (target.kind != ExpressionKind::Index && target.kind != ExpressionKind::Field)
				return false;

			const auto& table = *target.operands.front();

			return table.kind == ExpressionKind::Name && table.text == tableName;
		}

		std::string HookName(const Expression& target)
		{
			if (target.kind == ExpressionKind::Field)
				return target.text;

			const auto& key = *target.operands.back();

			return key.kind == ExpressionKind::String ? key.text : std::string();
		}

		void CollectNames(const Expression& expression, std::set<std::string>& names)
		{
			AnyExpression(expression, [&names](const Expression& part)
			{
				if (part.kind == ExpressionKind::Name)
					names.insert(part.text);

				return false;
			});
		}

		void CollectNames(const Statement& statement, std::set<std::string>& names)
		{
			for (const auto* expressions : { &statement.values, &statement.targets })
			{
				for (const auto& expression : *expressions)
					CollectNames(*expression, names);
			}

			for (const auto& block : statement.blocks)
			{
				for (const auto& nested : block)
					CollectNames(*nested, names);
			}
		}

		void CollectChangedNames(const Statement& statement, std::set<std::string>& names)
		{
			if (statement.kind == StatementKind::Local)
				names.insert(statement.names.begin(), statement.names.end());

			if (statement.kind == StatementKind::Function)
				names.insert(statement.names.front());

			for (const auto& target : statement.targets)
				CollectNames(*target, names);

			for (const auto& block : statement.blocks)
			{
				for (const auto& nested : block)
					CollectChangedNames(*nested, names);
			}
		}

		void CollectAssignedNames(const Block& block, std::set<std::string>& assignedNames)
		{
			VisitStatements(block, [&assignedNames](const Statement& statement)
			{
				if (statement.kind != StatementKind::Assign)
					return;

				for (const auto& target : statement.targets)
				{
					if (target->kind == ExpressionKind::Name)
						assignedNames.insert(target->text);
				}
			});
		}

		void CollectConditionNames(const Expression& condition, std::set<std::string>& names)
		{
			if (condition.kind == ExpressionKind::Name)
				names.insert(condition.text);

			if (condition.kind == ExpressionKind::Unary && condition.text == "not")
				CollectConditionNames(*condition.operands.front(), names);

			if (condition.kind == ExpressionKind::Binary && (condition.text == "and" || condition.text == "or"))
			{
				CollectConditionNames(*condition.operands[0], names);
				CollectConditionNames(*condition.operands[1], names);
			}
		}

		void CollectNilNames(const Block& block, std::set<std::string>& presenceNames, std::set<std::string>& nilNames)
		{
			const auto addName = [](const Expression& expression, std::set<std::string>& names)
			{
				if (expression.kind == ExpressionKind::Name)
					names.insert(expression.text);
			};

			VisitStatements(block, [&](const Statement& statement)
			{
				if (statement.kind == StatementKind::If || statement.kind == StatementKind::While)
				{
					for (const auto& condition : statement.values)
						CollectConditionNames(*condition, presenceNames);
				}

				if (statement.kind == StatementKind::Local)
				{
					for (size_t index = 0; index < statement.names.size(); index++)
					{
						const bool hasValue = index < statement.values.size() || (statement.values.size() == 1 && statement.values.front()->kind == ExpressionKind::Call);

						if (!hasValue || (index < statement.values.size() && statement.values[index]->kind == ExpressionKind::Nil))
							nilNames.insert(statement.names[index]);
					}
				}

				if (statement.kind == StatementKind::Assign && statement.targets.size() == 1 && statement.values.size() == 1 && statement.values.front()->kind == ExpressionKind::Nil)
					addName(*statement.targets.front(), nilNames);

				for (const auto* expressions : { &statement.values, &statement.targets })
				{
					for (const auto& expression : *expressions)
					{
						AnyExpression(*expression, [&](const Expression& part)
						{
							if (part.kind == ExpressionKind::Unary && part.text == "not")
								CollectConditionNames(*part.operands.front(), presenceNames);

							const auto& left = part.operands.empty() ? part : *part.operands.front();
							const bool leftIsAnd = left.kind == ExpressionKind::Binary && left.text == "and";

							if (part.kind == ExpressionKind::Binary && part.text == "and")
								CollectConditionNames(left, presenceNames);

							if (part.kind == ExpressionKind::Binary && part.text == "or")
								CollectConditionNames(leftIsAnd ? *left.operands.front() : left, presenceNames);

							if (part.kind == ExpressionKind::Binary && (part.text == "==" || part.text == "~="))
							{
								if (part.operands[0]->kind == ExpressionKind::Nil)
									addName(*part.operands[1], nilNames);

								if (part.operands[1]->kind == ExpressionKind::Nil)
									addName(*part.operands[0], nilNames);
							}

							return false;
						});
					}
				}
			});
		}

		bool IsLiteralInteger(const Expression& expression, int64_t& value)
		{
			if (expression.kind == ExpressionKind::Integer)
			{
				value = expression.integer;
				return true;
			}

			if (expression.kind == ExpressionKind::Unary && expression.text == "-" && expression.operands.front()->kind == ExpressionKind::Integer)
			{
				value = -expression.operands.front()->integer;
				return true;
			}

			return false;
		}

		std::string IdentifierPart(const std::string& text)
		{
			std::string identifier;

			for (const char character : text)
				identifier += (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') ? character : '_';

			return identifier;
		}

		class Translator
		{
		public:
			Translator(const Options& options, Inference& inference) : options(options), dialect(DialectOf(options.language)), inference(inference), pointerSize(options.pointerSize) {}

			Code Run(const Block& chunk)
			{
				CollectAssignedNames(chunk, assignedNames);
				CollectNilNames(chunk, presenceNames, nilNames);

				scopes.emplace_back();
				currentBody = &chunk;

				for (const auto& statement : chunk)
				{
					if (statement->kind == StatementKind::Assign && statement->targets.size() == 1 && IsTableEntry(*statement->targets.front(), decryptTableName))
						scriptHooks.push_back(HookName(*statement->targets.front()));
				}

				const auto neededStatements = options.skipsUnused ? NeededStatements(chunk) : std::set<const Statement*>();

				for (const auto& statement : chunk)
				{
					if (!options.skipsUnused || neededStatements.contains(statement.get()))
						TranslateTopLevel(*statement);
				}

				std::string recordCode;

				for (const auto& record : records)
				{
					const auto definition = dialect.RecordDefinition(record);

					if (!definition.empty())
						recordCode += definition + "\n";
				}

				Code code;
				code.source = recordCode + moduleCode.str();
				code.source += (code.source.empty() ? "" : "\n") + dialect.Function("InitializeScript", {}, {}, initializeCode.str());
				code.hooks = std::move(definedHooks);
				code.fieldHooks = std::move(fieldHooks);
				code.skippedHooks = std::move(skippedHooks);

				return code;
			}

		private:
			struct Declaration
			{
				Symbol symbol;
				std::string value;
				std::string presenceValue;
				bool hasValue = false;
				bool isConstantValue = false;
			};

			const Options& options;
			const Dialect& dialect;
			Inference& inference;
			int pointerSize = 8;
			std::vector<std::string> fieldHooks;
			std::vector<std::string> skippedHooks;
			std::set<std::string> assignedNames;
			std::set<std::string> presenceNames;
			std::set<std::string> nilNames;
			std::vector<std::string> scriptHooks;
			std::vector<std::unordered_map<std::string, Symbol>> scopes;
			std::set<std::string> moduleNames;
			std::set<std::string> functionNames;
			std::vector<std::string> definedHooks;
			std::vector<ValueType> records;
			std::map<std::string, ValueType> recordNames;
			std::ostringstream moduleCode;
			std::ostringstream initializeCode;
			std::vector<std::vector<ValueType>>* currentReturns = nullptr;
			const Block* currentBody = nullptr;
			int unusedCounter = 0;
			bool insideFunction = false;
			std::string hookInput;
			std::optional<Type> hookReturnType;
			std::set<std::string> initializeNames;
			const Statement* previousDeclaration = nullptr;
			const Statement* previousInitializeStatement = nullptr;
			bool previousWasFunction = false;

			[[nodiscard]] std::set<const Statement*> NeededStatements(const Block& chunk) const
			{
				std::set<const Statement*> needed;
				std::set<std::string> neededNames;

				for (bool changed = true; changed;)
				{
					changed = false;

					for (const auto& statement : chunk)
					{
						if (needed.contains(statement.get()) || !IsNeeded(*statement, neededNames))
							continue;

						needed.insert(statement.get());
						CollectNames(*statement, neededNames);
						changed = true;
					}
				}

				return needed;
			}

			[[nodiscard]] bool IsNeeded(const Statement& statement, const std::set<std::string>& neededNames) const
			{
				if (statement.kind == StatementKind::Assign && statement.targets.size() == 1 && IsTableEntry(*statement.targets.front(), decryptTableName))
				{
					const auto hook = options.describeHook(HookName(*statement.targets.front()), scriptHooks);

					return !hook || hook->has_value();
				}

				std::set<std::string> usedNames;
				CollectNames(statement, usedNames);

				if (usedNames.contains(std::string(decryptTableName)))
					return true;

				std::set<std::string> changedNames;
				CollectChangedNames(statement, changedNames);

				return std::ranges::any_of(changedNames, [&neededNames](const std::string& name) { return neededNames.contains(name); });
			}

			void Learn(const void* key, const ValueType& type)
			{
				if (!key || type.kind == Type::Unknown || type.kind == Type::Nil)
					return;

				const auto found = inference.learned.find(key);

				if (found == inference.learned.end())
				{
					inference.learned.emplace(key, type);
					inference.hasChanged = true;
					return;
				}

				auto merged = Merge(found->second, type);

				if (merged == found->second)
					return;

				found->second = std::move(merged);
				inference.hasChanged = true;
			}

			[[nodiscard]] std::optional<ValueType> Learned(const void* key) const
			{
				const auto found = key ? inference.learned.find(key) : inference.learned.end();

				if (found == inference.learned.end())
					return std::nullopt;

				return found->second;
			}

			void LearnPlace(const Expression& place, const ValueType& type)
			{
				if (type.kind == Type::Unknown || type.kind == Type::Nil)
					return;

				if (place.kind == ExpressionKind::Name)
				{
					if (const auto* symbol = Find(place.text); symbol && symbol->kind == Symbol::Kind::Variable)
						Learn(symbol->learnKey, type);

					return;
				}

				if (place.kind == ExpressionKind::Field)
				{
					LearnPlace(*place.operands.front(), RecordWith(FieldName(place.text), type));
					return;
				}

				if (place.kind != ExpressionKind::Index)
					return;

				const auto& key = *place.operands.back();

				if (key.kind == ExpressionKind::String)
				{
					const auto table = TranslateExpression(*place.operands.front());

					if (table.Single().kind != Type::Table)
					{
						LearnPlace(*place.operands.front(), RecordWith(FieldName(key.text), type));
						return;
					}
				}

				LearnPlace(*place.operands.front(), ValueType::TableOf(TranslateExpression(key).Single(), type));
			}

			void RequireKnown(const ValueType& type, const int line, const std::string& name) const
			{
				if (inference.isStrict && HasUnknown(type))
					throw TranslationError(line, std::format("the kind of value {} holds can't be found out; give it a value", name));
			}

			void RegisterType(const ValueType& type)
			{
				for (const auto& part : type.parts)
					RegisterType(part);

				if (type.kind != Type::Record || std::ranges::contains(records, type))
					return;

				const auto name = RecordName(type);

				if (const auto found = recordNames.find(name); found != recordNames.end())
				{
					if (inference.isStrict && found->second != type)
						throw std::runtime_error(std::format("two tables with the fields of {} hold different kinds of values", name));

					return;
				}

				recordNames.emplace(name, type);
				records.push_back(type);
			}

			void BeginDeclaration(const Statement& statement)
			{
				const bool afterGap = previousDeclaration && statement.line > previousDeclaration->line + 1;

				if (previousWasFunction || afterGap)
					moduleCode << "\n";

				previousDeclaration = &statement;
				previousWasFunction = false;
			}

			void BeginFunction()
			{
				if (previousDeclaration || previousWasFunction)
					moduleCode << "\n";

				previousDeclaration = nullptr;
				previousWasFunction = true;
			}

			void BeginInitializeStatement(const Statement& statement)
			{
				if (previousInitializeStatement && NeedsBlankLine(*previousInitializeStatement, statement))
					initializeCode << "\n";

				previousInitializeStatement = &statement;
			}

			[[nodiscard]] bool IsReserved(const std::string& name) const { return std::ranges::contains(dialect.ReservedNames(), name) || name.starts_with("Decrypt"); }

			[[nodiscard]] std::string FieldName(const std::string& luaName) const { return IsReserved(luaName) ? luaName + "Field" : luaName; }

			std::string DeclareName(const std::string& luaName)
			{
				if (luaName == "_")
					return std::format("unused{}", unusedCounter++);

				auto& usedNames = insideFunction ? functionNames : moduleNames;

				std::string candidate = IsReserved(luaName) ? luaName + "Value" : luaName;
				std::string unique = candidate;

				for (int suffix = 2; usedNames.contains(unique) || (insideFunction && moduleNames.contains(unique)); suffix++)
					unique = candidate + std::to_string(suffix);

				usedNames.insert(unique);

				return unique;
			}

			Symbol& Bind(const std::string& luaName, Symbol symbol)
			{
				auto& scope = scopes.back();

				scope[luaName] = std::move(symbol);

				return scope[luaName];
			}

			const Symbol* Find(const std::string& luaName) const
			{
				for (auto scope = scopes.rbegin(); scope != scopes.rend(); ++scope)
				{
					if (const auto found = scope->find(luaName); found != scope->end())
						return &found->second;
				}

				return nullptr;
			}

			static std::string Indent(const int depth) { return std::string(static_cast<size_t>(depth), '\t'); }

			static std::string BuiltinPath(const Expression& expression)
			{
				if (expression.kind != ExpressionKind::Field || expression.operands.front()->kind != ExpressionKind::Name)
					return {};

				return expression.operands.front()->text + "." + expression.text;
			}

			std::string BuiltinOf(const Expression& expression) const
			{
				if (expression.kind == ExpressionKind::Name)
				{
					const auto* symbol = Find(expression.text);

					if (symbol && symbol->kind == Symbol::Kind::Builtin)
						return symbol->builtin;

					static const std::set<std::string> globals{ "Log", "print", "error", "Hex", "tostring", "ipairs", "pairs" };

					if (!symbol && globals.contains(expression.text))
						return expression.text;

					return {};
				}

				const auto path = BuiltinPath(expression);

				if (path.empty() || Find(expression.operands.front()->text))
					return {};

				return path;
			}

			[[nodiscard]] std::string ModuleOf(const Expression& expression) const
			{
				if (expression.kind == ExpressionKind::Name)
				{
					const auto* symbol = Find(expression.text);

					return symbol && symbol->kind == Symbol::Kind::Module ? symbol->code : std::string();
				}

				if (expression.kind != ExpressionKind::Call)
					return {};

				const auto builtin = BuiltinOf(*expression.operands.front());

				if (builtin == "Process.MainModule" && expression.operands.size() == 1)
					return dialect.ModuleBase(nullptr);

				if (builtin == "Process.FindModule" && expression.operands.size() == 2 && expression.operands.back()->kind == ExpressionKind::String)
					return dialect.ModuleBase(&expression.operands.back()->text);

				return {};
			}

			static bool IsKnownBuiltin(const std::string& path)
			{
				static const std::set<std::string> builtins{
					"Bits.Rol8",
					"Bits.Rol16",
					"Bits.Rol32",
					"Bits.Rol64",
					"Bits.Ror8",
					"Bits.Ror16",
					"Bits.Ror32",
					"Bits.Ror64",
					"Bits.Bswap16",
					"Bits.Bswap32",
					"Bits.Bswap64",
					"Bits.Clmul",
					"Bits.ClmulHigh",
					"Process.Base",
					"Process.ReadU8",
					"Process.ReadU16",
					"Process.ReadU32",
					"Process.ReadU64",
					"Process.ReadPointer",
					"Process.ReadI8",
					"Process.ReadI16",
					"Process.ReadI32",
					"Process.ReadI64",
					"Process.ReadString",
					"Process.ReadWideString",
					"math.min",
					"math.max",
					"string.byte",
					"string.char",
					"string.format",
					"string.len",
					"string.sub",
					"table.concat",
					"Hex",
					"tostring",
				};

				return builtins.contains(path);
			}

			[[nodiscard]] bool IsJoined(const std::string& tableName) const
			{
				return AnyExpression(*currentBody, [&](const Expression& expression)
				{ return expression.kind == ExpressionKind::Call && expression.operands.size() > 1 && IsName(*expression.operands[1], tableName) && BuiltinOf(*expression.operands.front()) == "table.concat"; });
			}

			[[nodiscard]] bool IsUsedAsText(const Block& body, const std::string& parameterName) const
			{
				return AnyExpression(body, [&](const Expression& expression)
				{
					const auto& operands = expression.operands;

					if (expression.kind == ExpressionKind::MethodCall || (expression.kind == ExpressionKind::Unary && expression.text == "#"))
						return IsName(*operands.front(), parameterName);

					if (expression.kind == ExpressionKind::Binary && expression.text == "..")
						return IsName(*operands[0], parameterName) || IsName(*operands[1], parameterName);

					if (expression.kind != ExpressionKind::Call || operands.size() < 2)
						return false;

					const auto builtin = BuiltinOf(*operands.front());

					if (builtin == "string.byte" || builtin == "string.len" || builtin == "string.sub")
						return IsName(*operands[1], parameterName);

					const auto* symbol = operands.front()->kind == ExpressionKind::Name ? Find(operands.front()->text) : nullptr;

					if (!symbol || symbol->kind != Symbol::Kind::Function)
						return false;

					for (size_t index = 0; index < symbol->parameterTypes.size() && index + 1 < operands.size(); index++)
					{
						if (symbol->parameterTypes[index].kind == Type::Text && IsName(*operands[index + 1], parameterName))
							return true;
					}

					return false;
				});
			}

			[[nodiscard]] bool NeedsPresence(const std::string& luaName, const ValueType& type) const
			{
				if (type.kind == Type::Integer || type.kind == Type::Text)
					return presenceNames.contains(luaName) || nilNames.contains(luaName);

				return type.kind == Type::Boolean && nilNames.contains(luaName);
			}

			[[nodiscard]] std::string DefaultValue(const ValueType& type) const
			{
				switch (type.kind)
				{
				case Type::Boolean: return "false";
				case Type::Text: return dialect.Text({});
				case Type::Table:
				case Type::Record: return dialect.Null(type);
				default: return dialect.Zero();
				}
			}

			[[nodiscard]] static Variable VariableOf(const Symbol& symbol) { return { symbol.code, symbol.type, symbol.isShared, symbol.isConstant }; }

			[[nodiscard]] static Variable PresenceOf(const Symbol& symbol) { return { symbol.presence, Type::Boolean, symbol.isShared, false }; }

			Declaration Prepare(const std::string& name, const void* key, const Expression* valueExpression, const int line)
			{
				const bool hasValue = valueExpression && valueExpression->kind != ExpressionKind::Nil;
				const auto learned = Learned(key);

				std::optional<ValueType> expected = learned;

				if (inference.isStrict && hasValue && valueExpression->kind == ExpressionKind::Table)
					expected = Concrete(learned.value_or(ValueType::TableOf(Type::Unknown, Type::Unknown)), IsJoined(name));

				Value value;
				ValueType type = Type::Unknown;

				if (hasValue)
				{
					value = TranslateExpression(*valueExpression, expected ? &*expected : nullptr);
					type = RequireSingle(value, line);
				}

				if (learned)
				{
					if (!Compatible(*learned, type))
						throw TranslationError(line, std::format("{} holds {} and can't take {}", name, DescribeType(*learned), DescribeType(type)));

					type = Merge(*learned, type);
				}

				if (inference.isStrict)
					type = Concrete(type, IsJoined(name));

				RequireKnown(type, line, name);
				RegisterType(type);

				Declaration declaration;
				declaration.hasValue = hasValue;
				declaration.isConstantValue = hasValue && value.isConstant;
				declaration.value = hasValue ? Plain(value) : DefaultValue(type);
				declaration.symbol.type = type;
				declaration.symbol.learnKey = key;

				if (NeedsPresence(name, type))
					declaration.presenceValue = !hasValue ? "false" : value.presenceCode.empty() ? "true" : value.presenceCode;

				return declaration;
			}

			void TranslateTopLevel(const Statement& statement)
			{
				switch (statement.kind)
				{
				case StatementKind::Local: TranslateModuleLocal(statement); return;

				case StatementKind::Function: TranslateHelperFunction(statement.names.front(), statement.names.front(), statement, 1, statement.line); return;

				case StatementKind::Assign:
					if (statement.targets.size() == 1 && IsTableEntry(*statement.targets.front(), decryptTableName))
					{
						TranslateHook(statement);
						return;
					}

					if (statement.targets.size() == 1 && IsTableEntry(*statement.targets.front(), findTableName))
						return;

					if (statement.targets.size() == 1 && IsTableEntry(*statement.targets.front(), execTableName))
						return;

					break;

				case StatementKind::Return: throw TranslationError(statement.line, "the script can't return a value");

				default: break;
				}

				BeginInitializeStatement(statement);

				insideFunction = true;
				std::swap(functionNames, initializeNames);

				TranslateStatement(statement, initializeCode, 2);

				std::swap(functionNames, initializeNames);
				insideFunction = false;
			}

			[[nodiscard]] bool IsFunctionTable(const Expression& expression) const
			{
				if (expression.kind != ExpressionKind::Table || expression.operands.empty())
					return false;

				return std::ranges::all_of(expression.operands, [this](const auto& value)
				{
					if (value->kind == ExpressionKind::Function)
						return true;

					const auto* symbol = value->kind == ExpressionKind::Name ? Find(value->text) : nullptr;

					return symbol && symbol->kind == Symbol::Kind::Function;
				});
			}

			void TranslateModuleLocal(const Statement& statement)
			{
				if (statement.values.size() == 1 && statement.names.size() > 1)
				{
					const auto value = TranslateValues(*statement.values.front());

					if (value.types.size() < statement.names.size())
						throw TranslationError(statement.line, "the call doesn't return enough values for these names");

					std::vector<Variable> variables;
					std::vector<Symbol> presentSymbols;

					for (size_t index = 0; index < statement.names.size(); index++)
					{
						Symbol symbol;
						symbol.type = value.types[index];
						symbol.code = DeclareName(statement.names[index]);
						symbol.isShared = true;
						symbol.learnKey = &statement.names[index];

						RegisterType(symbol.type);

						BeginDeclaration(statement);
						moduleCode << "\t" << dialect.SharedVariable(VariableOf(symbol)) << "\n";

						if (NeedsPresence(statement.names[index], symbol.type))
						{
							symbol.presence = DeclareName(statement.names[index] + "Present");
							moduleCode << "\t" << dialect.SharedVariable(PresenceOf(symbol)) << "\n";
							presentSymbols.push_back(symbol);
						}

						Bind(statement.names[index], symbol);
						variables.push_back(VariableOf(symbol));
					}

					BeginInitializeStatement(statement);
					initializeCode << "\t\t" << dialect.AssignedTogether(variables, Plain(value), value.types.size()) << "\n";

					for (const auto& symbol : presentSymbols)
						initializeCode << "\t\t" << dialect.Assigned(PresenceOf(symbol), "true") << "\n";

					return;
				}

				if (statement.values.size() > statement.names.size())
					throw TranslationError(statement.line, "there are more values than names");

				for (size_t index = 0; index < statement.names.size(); index++)
				{
					const auto& name = statement.names[index];
					const auto* valueExpression = index < statement.values.size() ? statement.values[index].get() : nullptr;

					if (valueExpression && valueExpression->kind == ExpressionKind::Function)
					{
						TranslateHelperFunction(name, name, *valueExpression->function, 0, valueExpression->line);
						continue;
					}

					if (valueExpression && IsFunctionTable(*valueExpression))
					{
						TranslateFunctionTable(name, *valueExpression);
						continue;
					}

					if (const auto builtin = valueExpression ? BuiltinOf(*valueExpression) : std::string(); !builtin.empty())
					{
						if (!IsKnownBuiltin(builtin))
							throw TranslationError(statement.line, std::format("{} isn't available in generated decryption", builtin));

						Symbol symbol;
						symbol.kind = Symbol::Kind::Builtin;
						symbol.builtin = builtin;

						Bind(name, symbol);
						continue;
					}

					if (const auto module = valueExpression ? ModuleOf(*valueExpression) : std::string(); !module.empty())
					{
						Symbol symbol;
						symbol.kind = Symbol::Kind::Module;
						symbol.code = module;

						Bind(name, symbol);
						continue;
					}

					auto declaration = Prepare(name, &statement.names[index], valueExpression, statement.line);
					auto& symbol = declaration.symbol;

					const bool hasPresence = !declaration.presenceValue.empty();
					const bool isConstant = declaration.isConstantValue && !assignedNames.contains(name) && !symbol.type.IsHandle() && !hasPresence;

					symbol.code = DeclareName(name);
					symbol.isConstant = isConstant;
					symbol.isShared = !isConstant;

					if (hasPresence)
						symbol.presence = DeclareName(name + "Present");

					Bind(name, symbol);

					BeginDeclaration(statement);

					if (isConstant)
					{
						moduleCode << "\t" << dialect.Constant(VariableOf(symbol), declaration.value) << "\n";
						continue;
					}

					moduleCode << "\t" << (symbol.type.kind == Type::Integer ? dialect.SharedInteger(VariableOf(symbol)) : dialect.SharedVariable(VariableOf(symbol))) << "\n";

					if (hasPresence)
						moduleCode << "\t" << dialect.SharedVariable(PresenceOf(symbol)) << "\n";

					if (!declaration.hasValue)
						continue;

					BeginInitializeStatement(statement);

					if (hasPresence)
						initializeCode << "\t\t" << dialect.Assigned(PresenceOf(symbol), declaration.presenceValue) << "\n";

					initializeCode << "\t\t" << dialect.Assigned(VariableOf(symbol), declaration.value) << "\n";
				}
			}

			ValueType RequireSingle(const Value& value, const int line) const
			{
				if (value.types.size() != 1 || value.Single().kind == Type::Nil)
					throw TranslationError(line, "this has to be a single value");

				return value.Single();
			}

			static std::unique_ptr<Statement> CallingFunction(const Expression& name, const size_t parameterCount, const std::vector<std::string>& parameterNames)
			{
				const auto makeName = [line = name.line](const std::string& text)
				{
					auto expression = std::make_unique<Expression>();
					expression->kind = ExpressionKind::Name;
					expression->line = line;
					expression->text = text;

					return expression;
				};

				auto call = std::make_unique<Expression>();
				call->kind = ExpressionKind::Call;
				call->line = name.line;
				call->operands.push_back(makeName(name.text));

				auto function = std::make_unique<Statement>();
				function->kind = StatementKind::Function;
				function->line = name.line;

				for (size_t index = 0; index < std::min(parameterCount, parameterNames.size()); index++)
				{
					function->names.push_back(parameterNames[index]);
					call->operands.push_back(makeName(parameterNames[index]));
				}

				auto result = std::make_unique<Statement>();
				result->kind = StatementKind::Return;
				result->line = name.line;
				result->values.push_back(std::move(call));

				function->blocks.emplace_back();
				function->blocks.back().push_back(std::move(result));

				return function;
			}

			void TranslateHook(const Statement& statement)
			{
				const auto& target = *statement.targets.front();
				const auto& key = *target.operands.back();

				std::string hookName;

				if (target.kind == ExpressionKind::Field)
					hookName = target.text;
				else if (key.kind == ExpressionKind::String)
					hookName = key.text;
				else
					throw TranslationError(statement.line, "Decrypt keys have to be strings like Decrypt[\"Name\"]");

				const auto* namedFunction = statement.values.size() == 1 && statement.values.front()->kind == ExpressionKind::Name ? Find(statement.values.front()->text) : nullptr;
				const bool callsNamedFunction = namedFunction && namedFunction->kind == Symbol::Kind::Function;

				if (statement.values.size() != 1 || (statement.values.front()->kind != ExpressionKind::Function && !callsNamedFunction))
					throw TranslationError(statement.line, std::format("{} has to be a function", hookName));

				const auto description = options.describeHook(hookName, scriptHooks);

				if (!description)
					throw TranslationError(statement.line, description.error());

				if (!*description)
					return;

				const auto& hook = **description;

				if (std::ranges::contains(definedHooks, hookName))
					throw TranslationError(statement.line, std::format("{} is defined twice", hookName));

				if (!hook.isOptional)
				{
					TranslateHookFunction(statement, hookName, hook, namedFunction);
					return;
				}

				const auto scopeCount = scopes.size();
				const auto* enclosingBody = currentBody;

				try
				{
					TranslateHookFunction(statement, hookName, hook, namedFunction);
				}
				catch (const std::exception& error)
				{
					scopes.resize(scopeCount);
					currentReturns = nullptr;
					currentBody = enclosingBody;
					insideFunction = false;
					hookInput.clear();
					hookReturnType.reset();

					std::erase(fieldHooks, hookName);
					skippedHooks.push_back(std::format("{}: {}", hookName, error.what()));
				}
			}

			void TranslateHookFunction(const Statement& statement, const std::string& hookName, const Hook& hook, const Symbol* namedFunction)
			{
				const bool callsNamedFunction = namedFunction && namedFunction->kind == Symbol::Kind::Function;

				if (hook.isField)
					fieldHooks.push_back(hookName);

				const auto& defaultNames = hook.parameterNames;
				const auto callingFunction = callsNamedFunction ? CallingFunction(*statement.values.front(), namedFunction->parameterTypes.size(), defaultNames) : nullptr;
				const auto& function = callingFunction ? *callingFunction : *statement.values.front()->function;
				const auto& parameters = function.names;

				const auto& parameterTypes = hook.parameterTypes;

				if (parameters.size() > defaultNames.size())
					throw TranslationError(statement.line, std::format("{} takes at most {} parameters", hookName, defaultNames.size()));

				insideFunction = true;
				functionNames.clear();
				scopes.emplace_back();

				std::vector<Parameter> signature;
				std::string firstParameter;

				for (size_t index = 0; index < defaultNames.size(); index++)
				{
					const bool named = index < parameters.size() && parameters[index] != "_";
					const auto code = DeclareName(named ? parameters[index] : defaultNames[index]);

					if (named)
					{
						Symbol symbol;
						symbol.type = parameterTypes[index];
						symbol.code = code;

						Bind(parameters[index], symbol);
					}

					if (index == 0)
						firstParameter = code;

					const bool used = named && UsesName(function.blocks.front(), parameters[index]);

					signature.push_back({ code, parameterTypes[index], used || (index == 0 && !EndsWithReturn(function.blocks.front())) });
				}

				std::vector<std::vector<ValueType>> returns;
				currentReturns = &returns;

				const auto* enclosingBody = std::exchange(currentBody, &function.blocks.front());

				const bool changesInput = options.failuresKeepInput && !parameters.empty() && assignedNames.contains(parameters.front());

				if (options.failuresKeepInput)
					hookInput = changesInput ? DeclareName("rawValue") : firstParameter;

				hookReturnType = hook.returnType;

				std::ostringstream body;
				TranslateBlock(function.blocks.front(), body, 2);

				const bool needsRawValue = changesInput && (!EndsWithReturn(function.blocks.front()) || body.view().contains(dialect.Return({ hookInput })));
				const auto rawValue = needsRawValue ? std::format("\t\t{}\n\n", dialect.DeclaredInput({ hookInput, parameterTypes.front() }, firstParameter)) : std::string();

				for (const auto& returnTypes : returns)
				{
					if (returnTypes.size() != 1 || !Compatible(returnTypes.front(), hook.returnType))
						throw TranslationError(function.line, std::format("{} has to return {}", hookName, hook.returnType == Type::Text ? "one string" : "one integer"));
				}

				BeginFunction();
				auto code = rawValue + body.str();

				if (!EndsWithReturn(function.blocks.front()))
				{
					const bool returnsInput = !hookInput.empty() || hook.returnType == parameterTypes.front();
					code += std::format("\n\t\t{}\n", returnsInput ? dialect.Return({ hookInput.empty() ? firstParameter : hookInput }) : dialect.ReturnDefault({ hook.returnType }));
				}

				moduleCode << dialect.Function(hook.functionName, signature, { hook.returnType }, code);

				scopes.pop_back();
				currentReturns = nullptr;
				currentBody = enclosingBody;
				insideFunction = false;
				hookInput.clear();
				hookReturnType.reset();

				definedHooks.push_back(hookName);
			}

			void TranslateHelperFunction(const std::string& luaName, const std::string& codeName, const Statement& function, const size_t firstParameter, const int line)
			{
				if (insideFunction)
					throw TranslationError(line, "functions can only be defined at the top of the script");

				const auto functionCode = DeclareName(codeName);

				Symbol functionSymbol;
				functionSymbol.kind = Symbol::Kind::Function;
				functionSymbol.code = dialect.FunctionName(functionCode);

				for (size_t index = firstParameter; index < function.names.size(); index++)
				{
					const auto* key = &function.names[index];
					const auto fallback = IsUsedAsText(function.blocks.front(), function.names[index]) ? Type::Text : Type::Integer;

					auto type = Learned(key).value_or(inference.isStrict ? ValueType(fallback) : ValueType(Type::Unknown));

					if (inference.isStrict)
						type = Concrete(type);

					RegisterType(type);

					functionSymbol.parameterTypes.push_back(type);
					functionSymbol.parameterKeys.push_back({ key });
				}

				functionSymbol.returnsKnown = false;

				Bind(luaName, functionSymbol);

				insideFunction = true;
				functionNames.clear();
				scopes.emplace_back();

				std::vector<Parameter> signature;

				for (size_t index = firstParameter; index < function.names.size(); index++)
				{
					const auto code = DeclareName(function.names[index]);
					const auto& type = functionSymbol.parameterTypes[index - firstParameter];

					Symbol symbol;
					symbol.type = type;
					symbol.code = code;

					if (function.names[index] != "_")
						Bind(function.names[index], symbol);

					signature.push_back({ code, type, UsesName(function.blocks.front(), function.names[index]) });
				}

				std::vector<std::vector<ValueType>> returns;
				currentReturns = &returns;

				const auto* enclosingBody = std::exchange(currentBody, &function.blocks.front());

				std::ostringstream body;
				TranslateBlock(function.blocks.front(), body, 2);

				std::vector<ValueType> returnTypes;

				for (const auto& types : returns)
				{
					if (types.empty())
						continue;

					if (returnTypes.empty())
					{
						returnTypes = types;
						continue;
					}

					const bool sameShape = types.size() == returnTypes.size() && std::ranges::equal(types, returnTypes, Compatible);

					if (!sameShape)
						throw TranslationError(line, std::format("{} returns different kinds of values", luaName));

					for (size_t index = 0; index < types.size(); index++)
						returnTypes[index] = Merge(returnTypes[index], types[index]);
				}

				for (auto& type : returnTypes)
				{
					if (inference.isStrict)
						type = Concrete(type);

					RegisterType(type);
				}

				BeginFunction();
				auto code = body.str();

				if (!returnTypes.empty() && !EndsWithReturn(function.blocks.front()))
					code += std::format("\n\t\t{}\n", defaultReturnMark);

				const auto defaultReturn = dialect.ReturnDefault(returnTypes);

				for (size_t position = code.find(defaultReturnMark); position != std::string::npos; position = code.find(defaultReturnMark, position + defaultReturn.size()))
					code.replace(position, defaultReturnMark.size(), defaultReturn);

				moduleCode << dialect.Function(functionCode, signature, returnTypes, code);

				scopes.pop_back();
				currentReturns = nullptr;
				currentBody = enclosingBody;
				insideFunction = false;

				auto& registered = scopes.back()[luaName];
				registered.returns = returnTypes;
				registered.returnsKnown = true;
			}

			void TranslateFunctionTable(const std::string& luaName, const Expression& table)
			{
				Symbol tableSymbol;
				tableSymbol.kind = Symbol::Kind::FunctionTable;

				int64_t position = 0;
				bool hasTextKeys = false;
				bool hasIntegerKeys = false;

				for (size_t index = 0; index < table.operands.size(); index++)
				{
					const auto* key = table.keys[index].get();
					const auto& value = *table.operands[index];

					FunctionEntry entry;
					std::string suffix;

					if (!key)
						entry.integerKey = ++position;
					else if (key->kind == ExpressionKind::String)
						entry.textKey = key->text;
					else if (!IsLiteralInteger(*key, entry.integerKey))
						throw TranslationError(key->line, "the keys of a table of functions have to be integers or strings");

					if (!key || key->kind != ExpressionKind::String)
					{
						hasIntegerKeys = true;
						suffix = entry.integerKey < 0 ? "Minus" + std::to_string(-entry.integerKey) : std::to_string(entry.integerKey);
					}
					else
					{
						hasTextKeys = true;
						suffix = "_" + IdentifierPart(entry.textKey);
					}

					const Symbol* function = nullptr;

					if (value.kind == ExpressionKind::Function)
					{
						const auto entryName = std::format("{}[{}]", luaName, suffix);

						TranslateHelperFunction(entryName, luaName + suffix, *value.function, 0, value.line);
						function = Find(entryName);
					}
					else
					{
						function = Find(value.text);
					}

					entry.code = function->code;

					if (index == 0)
					{
						tableSymbol.parameterTypes = function->parameterTypes;
						tableSymbol.parameterKeys = function->parameterKeys;
						tableSymbol.returns = function->returns;
					}
					else
					{
						const bool sameParameters = function->parameterTypes.size() == tableSymbol.parameterTypes.size() && std::ranges::equal(function->parameterTypes, tableSymbol.parameterTypes, Compatible);
						const bool sameReturns = function->returns.size() == tableSymbol.returns.size() && std::ranges::equal(function->returns, tableSymbol.returns, Compatible);

						if (!sameParameters || !sameReturns)
							throw TranslationError(value.line, std::format("the functions in {} have to take and return the same kinds of values", luaName));

						for (size_t parameter = 0; parameter < function->parameterKeys.size(); parameter++)
						{
							auto& keys = tableSymbol.parameterKeys[parameter];
							keys.insert(keys.end(), function->parameterKeys[parameter].begin(), function->parameterKeys[parameter].end());
						}
					}

					tableSymbol.entries.push_back(std::move(entry));
				}

				if (hasTextKeys && hasIntegerKeys)
					throw TranslationError(table.line, std::format("the keys of {} have to be all integers or all strings", luaName));

				tableSymbol.keyType = hasTextKeys ? Type::Text : Type::Integer;

				const auto dispatcherCode = DeclareName(luaName);

				insideFunction = true;
				functionNames.clear();

				std::vector<Parameter> signature{ { DeclareName("key"), tableSymbol.keyType } };
				std::string arguments;

				for (size_t index = 0; index < tableSymbol.parameterTypes.size(); index++)
				{
					signature.push_back({ DeclareName(std::format("argument{}", index + 1)), tableSymbol.parameterTypes[index] });
					arguments += (index ? ", " : "") + signature.back().code;
				}

				std::string body;

				for (size_t index = 0; index < tableSymbol.entries.size(); index++)
				{
					const auto& entry = tableSymbol.entries[index];
					const auto keyCode = hasTextKeys ? dialect.Text(entry.textKey) : dialect.Integer(std::to_string(entry.integerKey));
					const auto condition = StripParentheses(dialect.Equal(tableSymbol.keyType.kind, signature.front().code, keyCode, true));
					const auto call = std::format("{}({})", entry.code, arguments);

					body += index ? dialect.ElseIf("\t\t", condition) : dialect.If("\t\t", condition);
					body += tableSymbol.returns.empty() ? std::format("\t\t\t{}\n\t\t\t{}\n", dialect.Evaluated(call), dialect.Return({})) : std::format("\t\t\t{}\n", dialect.Return({ call }));
				}

				body += dialect.End("\t\t");
				body += std::format("\n\t\t{}\n", dialect.ReturnDefault(tableSymbol.returns));

				insideFunction = false;

				BeginFunction();
				moduleCode << dialect.Function(dispatcherCode, signature, tableSymbol.returns, body);

				tableSymbol.code = dialect.FunctionName(dispatcherCode);

				Bind(luaName, tableSymbol);
			}

			void TranslateBlock(const Block& block, std::ostringstream& output, const int depth)
			{
				scopes.emplace_back();

				const Statement* previous = nullptr;

				for (const auto& statement : block)
				{
					if (previous && NeedsBlankLine(*previous, *statement))
						output << "\n";

					TranslateStatement(*statement, output, depth);
					previous = statement.get();
				}

				scopes.pop_back();
			}

			void TranslateStatement(const Statement& statement, std::ostringstream& output, const int depth)
			{
				const auto indent = Indent(depth);

				switch (statement.kind)
				{
				case StatementKind::Local: TranslateLocal(statement, output, depth); return;

				case StatementKind::Assign: TranslateAssign(statement, output, depth); return;

				case StatementKind::Call:
				{
					const auto& call = *statement.values.front();

					if (call.kind == ExpressionKind::Call)
					{
						const auto builtin = BuiltinOf(*call.operands.front());

						if (builtin == "Log" || builtin == "print")
							return;

						if (builtin == "error")
						{
							if (options.failuresKeepInput && hookInput.empty())
								throw TranslationError(statement.line, "error can only be used in the hook itself in generated decryption");

							output << indent << (!hookInput.empty() ? dialect.Return({ hookInput }) : hookReturnType ? dialect.ReturnDefault({ *hookReturnType }) : std::string(defaultReturnMark)) << "\n";
							return;
						}
					}

					const auto value = TranslateValues(call);
					output << indent << dialect.Evaluated(value.code) << "\n";
					return;
				}

				case StatementKind::If:
				{
					for (size_t index = 0; index < statement.values.size(); index++)
					{
						const auto condition = TranslateCondition(*statement.values[index]);

						output << (index ? dialect.ElseIf(indent, StripParentheses(condition)) : dialect.If(indent, StripParentheses(condition)));
						TranslateBlock(statement.blocks[index], output, depth + 1);
					}

					if (statement.blocks.size() > statement.values.size())
					{
						output << dialect.Else(indent);
						TranslateBlock(statement.blocks.back(), output, depth + 1);
					}

					output << dialect.End(indent);
					return;
				}

				case StatementKind::While:
				{
					const auto condition = TranslateCondition(*statement.values.front());

					output << dialect.While(indent, StripParentheses(condition));
					TranslateBlock(statement.blocks.front(), output, depth + 1);
					output << dialect.End(indent);
					return;
				}

				case StatementKind::NumericFor: TranslateNumericFor(statement, output, depth); return;

				case StatementKind::GenericFor: TranslateGenericFor(statement, output, depth); return;

				case StatementKind::Do:
					output << dialect.Do(indent);
					TranslateBlock(statement.blocks.front(), output, depth + 1);
					output << dialect.End(indent);
					return;

				case StatementKind::Return: TranslateReturn(statement, output, depth); return;

				case StatementKind::Break: output << indent << dialect.Break() << "\n"; return;

				case StatementKind::Function: throw TranslationError(statement.line, "functions can only be defined at the top of the script");
				}
			}

			void TranslateLocal(const Statement& statement, std::ostringstream& output, const int depth)
			{
				const auto indent = Indent(depth);

				if (statement.values.size() == 1 && statement.names.size() > 1)
				{
					const auto value = TranslateValues(*statement.values.front());

					if (value.types.size() < statement.names.size())
						throw TranslationError(statement.line, "the call doesn't return enough values for these names");

					std::vector<Variable> variables;
					std::vector<std::pair<std::string, Symbol>> symbols;

					for (size_t index = 0; index < value.types.size(); index++)
					{
						const bool named = index < statement.names.size();
						const auto code = DeclareName(named ? statement.names[index] : "_");

						variables.push_back({ code, value.types[index] });

						if (!named || statement.names[index] == "_")
							continue;

						Symbol symbol;
						symbol.type = value.types[index];
						symbol.code = code;
						symbol.learnKey = &statement.names[index];

						if (NeedsPresence(statement.names[index], symbol.type))
							symbol.presence = DeclareName(statement.names[index] + "Present");

						symbols.emplace_back(statement.names[index], symbol);
					}

					output << indent << dialect.DeclaredTogether(variables, Plain(value)) << "\n";

					for (auto& [luaName, symbol] : symbols)
					{
						if (!symbol.presence.empty())
							output << indent << dialect.Declared(PresenceOf(symbol), "true") << "\n";

						Bind(luaName, symbol);
					}

					return;
				}

				if (statement.values.size() > statement.names.size())
					throw TranslationError(statement.line, "there are more values than names");

				std::vector<std::pair<std::string, Symbol>> symbols;

				for (size_t index = 0; index < statement.names.size(); index++)
				{
					const auto& name = statement.names[index];
					const auto* valueExpression = index < statement.values.size() ? statement.values[index].get() : nullptr;

					if (valueExpression && valueExpression->kind == ExpressionKind::Function)
						throw TranslationError(statement.line, "functions can only be defined at the top of the script");

					if (const auto builtin = valueExpression ? BuiltinOf(*valueExpression) : std::string(); !builtin.empty())
					{
						if (!IsKnownBuiltin(builtin))
							throw TranslationError(statement.line, std::format("{} isn't available in generated decryption", builtin));

						Symbol symbol;
						symbol.kind = Symbol::Kind::Builtin;
						symbol.builtin = builtin;

						symbols.emplace_back(name, symbol);
						continue;
					}

					if (const auto module = valueExpression ? ModuleOf(*valueExpression) : std::string(); !module.empty())
					{
						Symbol symbol;
						symbol.kind = Symbol::Kind::Module;
						symbol.code = module;

						symbols.emplace_back(name, symbol);
						continue;
					}

					auto declaration = Prepare(name, &statement.names[index], valueExpression, statement.line);
					auto& symbol = declaration.symbol;

					symbol.code = DeclareName(name);

					if (!declaration.presenceValue.empty())
					{
						symbol.presence = DeclareName(name + "Present");
						output << indent << dialect.Declared(PresenceOf(symbol), declaration.presenceValue) << "\n";
					}

					output << indent << dialect.Declared(VariableOf(symbol), declaration.value) << "\n";
					symbols.emplace_back(name, symbol);
				}

				for (auto& [luaName, symbol] : symbols)
					Bind(luaName, symbol);
			}

			void TranslateAssign(const Statement& statement, std::ostringstream& output, const int depth)
			{
				const auto indent = Indent(depth);

				if (statement.targets.size() > 1)
				{
					if (statement.values.size() != 1)
						throw TranslationError(statement.line, "assign several names from one function call");

					const auto value = TranslateValues(*statement.values.front());

					if (value.types.size() < statement.targets.size())
						throw TranslationError(statement.line, "the call doesn't return enough values for these names");

					std::vector<Variable> variables;
					std::vector<const Symbol*> presentSymbols;

					for (size_t index = 0; index < statement.targets.size(); index++)
					{
						const auto& target = *statement.targets[index];

						if (target.kind != ExpressionKind::Name)
							throw TranslationError(statement.line, "only names can be assigned together");

						const auto* symbol = Find(target.text);

						if (!symbol || symbol->kind != Symbol::Kind::Variable)
							throw TranslationError(statement.line, std::format("{} has to be declared with local first", target.text));

						Learn(symbol->learnKey, value.types[index]);

						if (!Compatible(symbol->type, value.types[index]))
							throw TranslationError(statement.line, std::format("{} can't take {}", target.text, DescribeType(value.types[index])));

						if (!symbol->presence.empty())
							presentSymbols.push_back(symbol);

						variables.push_back(VariableOf(*symbol));
					}

					output << indent << dialect.AssignedTogether(variables, Plain(value), value.types.size()) << "\n";

					for (const auto* symbol : presentSymbols)
						output << indent << dialect.Assigned(PresenceOf(*symbol), "true") << "\n";

					return;
				}

				if (statement.values.size() != 1)
					throw TranslationError(statement.line, "assign one value at a time");

				const auto& target = *statement.targets.front();
				const auto& valueExpression = *statement.values.front();

				if (IsTableEntry(target, decryptTableName))
					throw TranslationError(statement.line, "hooks can only be defined at the top of the script");

				if (target.kind == ExpressionKind::Name)
				{
					TranslateNameAssign(target, valueExpression, output, indent, statement.line);
					return;
				}

				if (target.kind == ExpressionKind::Field || (target.kind == ExpressionKind::Index && target.operands.back()->kind == ExpressionKind::String))
				{
					const auto table = TranslateExpression(*target.operands.front());

					if (table.Single().kind != Type::Table || table.Single().Key().kind != Type::Text)
					{
						TranslateFieldAssign(target, table, target.kind == ExpressionKind::Field ? target.text : target.operands.back()->text, valueExpression, output, indent, statement.line);
						return;
					}
				}

				if (target.kind == ExpressionKind::Index || target.kind == ExpressionKind::Field)
				{
					TranslateEntryAssign(target, valueExpression, output, indent, statement.line);
					return;
				}

				throw TranslationError(statement.line, "this can't be assigned in generated decryption");
			}

			void TranslateNameAssign(const Expression& target, const Expression& valueExpression, std::ostringstream& output, const std::string& indent, const int line)
			{
				const auto* symbol = Find(target.text);

				if (!symbol || symbol->kind != Symbol::Kind::Variable)
					throw TranslationError(line, std::format("{} has to be declared with local first", target.text));

				if (valueExpression.kind == ExpressionKind::Nil)
				{
					if (!symbol->presence.empty())
						output << indent << dialect.Assigned(PresenceOf(*symbol), "false") << "\n";
					else if (symbol->type.IsHandle())
						output << indent << dialect.Assigned(VariableOf(*symbol), dialect.Null(symbol->type)) << "\n";
					else if (symbol->type.kind != Type::Unknown)
						throw TranslationError(line, std::format("{} holds {} and can't be nil", target.text, DescribeType(symbol->type)));

					return;
				}

				const auto value = TranslateExpression(valueExpression, &symbol->type);
				const auto type = RequireSingle(value, line);

				Learn(symbol->learnKey, type);

				if (!Compatible(symbol->type, type))
					throw TranslationError(line, std::format("{} holds {} and can't take {}", target.text, DescribeType(symbol->type), DescribeType(type)));

				if (!symbol->presence.empty())
					output << indent << dialect.Assigned(PresenceOf(*symbol), value.presenceCode.empty() ? "true" : value.presenceCode) << "\n";

				output << indent << dialect.Assigned(VariableOf(*symbol), Plain(value)) << "\n";
			}

			void TranslateFieldAssign(const Expression& target, const Value& record, const std::string& luaField, const Expression& valueExpression, std::ostringstream& output, const std::string& indent, const int line)
			{
				const auto field = FieldName(luaField);
				const auto& recordType = record.Single();
				const auto found = std::ranges::find(recordType.fields, field);
				const bool hasField = recordType.kind == Type::Record && found != recordType.fields.end();
				const auto* fieldType = hasField ? &recordType.parts[static_cast<size_t>(found - recordType.fields.begin())] : nullptr;

				const auto value = valueExpression.kind == ExpressionKind::Nil ? Value{ fieldType ? DefaultValue(*fieldType) : dialect.Zero(), { Type::Nil } } : TranslateExpression(valueExpression, fieldType);

				LearnPlace(*target.operands.front(), RecordWith(field, value.Single().kind == Type::Nil ? ValueType(Type::Unknown) : value.Single()));

				if (!hasField)
				{
					if (inference.isStrict || (recordType.kind != Type::Unknown && recordType.kind != Type::Record && !IsEmptyTable(recordType)))
						throw TranslationError(line, std::format("{} has no field {}", DescribeType(recordType), luaField));

					return;
				}

				if (value.Single().kind != Type::Nil && !Compatible(*fieldType, RequireSingle(value, line)))
					throw TranslationError(line, std::format("the field {} holds {} and can't take {}", luaField, DescribeType(*fieldType), DescribeType(value.Single())));

				output << indent << dialect.FieldAssigned(record.Place(), field, Plain(value)) << "\n";
			}

			void TranslateEntryAssign(const Expression& target, const Expression& valueExpression, std::ostringstream& output, const std::string& indent, const int line)
			{
				const auto table = TranslateExpression(*target.operands.front());
				const auto& tableType = table.Single();

				if (!MayBe(tableType, Type::Table))
					throw TranslationError(line, "only tables can be indexed");

				const bool knowsTable = tableType.kind == Type::Table;
				const auto key = target.kind == ExpressionKind::Field ? Value{ dialect.Text(target.text), { Type::Text } } : TranslateExpression(*target.operands.back(), knowsTable ? &tableType.Key() : nullptr);
				const auto keyType = RequireSingle(key, line);

				if (valueExpression.kind == ExpressionKind::Nil)
				{
					LearnPlace(*target.operands.front(), ValueType::TableOf(keyType, Type::Unknown));
					output << indent << dialect.EntryErased(table.Place(), Plain(key)) << "\n";
					return;
				}

				const auto value = TranslateExpression(valueExpression, knowsTable ? &tableType.Element() : nullptr);
				const auto valueType = RequireSingle(value, line);

				LearnPlace(*target.operands.front(), ValueType::TableOf(keyType, valueType));

				if (knowsTable && !Compatible(tableType.Key(), keyType))
					throw TranslationError(line, std::format("the keys of {} can't be {}", DescribeType(tableType), DescribeType(keyType)));

				if (knowsTable && !Compatible(tableType.Element(), valueType))
					throw TranslationError(line, std::format("{} can't take {}", DescribeType(tableType), DescribeType(valueType)));

				output << indent << dialect.EntryAssigned(table.Place(), Plain(key), Plain(value)) << "\n";
			}

			void TranslateNumericFor(const Statement& statement, std::ostringstream& output, const int depth)
			{
				const auto indent = Indent(depth);

				const auto start = TranslateInteger(*statement.values[0]);
				const auto limit = TranslateInteger(*statement.values[1]);

				int64_t step = 1;

				if (statement.values.size() > 2)
				{
					if (!IsLiteralInteger(*statement.values[2], step))
						throw TranslationError(statement.line, "the step of a for loop has to be a number");

					if (step == 0)
						throw TranslationError(statement.line, "the step of a for loop can't be 0");
				}

				scopes.emplace_back();

				const auto variable = DeclareName(statement.names.front());
				const auto limitName = DeclareName(statement.names.front() + "Limit");

				Symbol symbol;
				symbol.code = variable;

				Bind(statement.names.front(), symbol);

				const auto isNonNegativeLiteral = [](const Expression& expression) { return expression.kind == ExpressionKind::Integer && expression.integer >= 0; };
				const bool isUnsigned = step > 0 && isNonNegativeLiteral(*statement.values[0]) && isNonNegativeLiteral(*statement.values[1]);

				output << dialect.For(indent, { variable, start, limitName, limit, step, isUnsigned });
				TranslateBlock(statement.blocks.front(), output, depth + 1);
				output << dialect.End(indent);

				scopes.pop_back();
			}

			void TranslateGenericFor(const Statement& statement, std::ostringstream& output, const int depth)
			{
				const auto indent = Indent(depth);

				const auto* call = statement.values.size() == 1 && statement.values.front()->kind == ExpressionKind::Call ? statement.values.front().get() : nullptr;
				const auto iterator = call ? BuiltinOf(*call->operands.front()) : std::string();

				if ((iterator != "ipairs" && iterator != "pairs") || call->operands.size() != 2)
					throw TranslationError(statement.line, "generic for loops have to go over ipairs(table) or pairs(table)");

				if (statement.names.size() > 2)
					throw TranslationError(statement.line, "ipairs and pairs give a key and a value");

				const auto table = TranslateExpression(*call->operands[1]);
				const auto& tableType = table.Single();

				if (!MayBe(tableType, Type::Table))
					throw TranslationError(statement.line, std::format("{} can only go over a table, not {}", iterator, DescribeType(tableType)));

				const bool isOrdered = iterator == "ipairs";
				const bool knowsTable = tableType.kind == Type::Table;

				if (isOrdered && knowsTable && !MayBe(tableType.Key(), Type::Integer))
					throw TranslationError(statement.line, "ipairs needs a table with integer keys");

				scopes.emplace_back();

				Symbol keySymbol;
				keySymbol.type = isOrdered ? ValueType(Type::Integer) : knowsTable ? tableType.Key() : ValueType(Type::Unknown);
				keySymbol.code = DeclareName(statement.names.front());

				Symbol valueSymbol;
				valueSymbol.type = knowsTable ? tableType.Element() : ValueType(Type::Unknown);
				valueSymbol.code = DeclareName(statement.names.size() > 1 ? statement.names[1] : "_");

				if (statement.names.front() != "_")
					Bind(statement.names.front(), keySymbol);

				if (statement.names.size() > 1 && statement.names[1] != "_")
					Bind(statement.names[1], valueSymbol);

				output << dialect.ForEach(indent, { keySymbol.code, valueSymbol.code, table.Place(), isOrdered });
				TranslateBlock(statement.blocks.front(), output, depth + 1);
				output << dialect.End(indent);

				scopes.pop_back();
			}

			void TranslateReturn(const Statement& statement, std::ostringstream& output, const int depth)
			{
				if (!currentReturns)
					throw TranslationError(statement.line, "return is only allowed inside functions");

				const auto indent = Indent(depth);

				const bool returnsNothing = statement.values.empty() || (statement.values.size() == 1 && statement.values.front()->kind == ExpressionKind::Nil);

				if (returnsNothing && !hookInput.empty())
				{
					output << indent << dialect.Return({ hookInput }) << "\n";
					return;
				}

				if (returnsNothing && hookReturnType)
				{
					currentReturns->push_back({ *hookReturnType });
					output << indent << dialect.ReturnDefault({ *hookReturnType }) << "\n";
					return;
				}

				if (returnsNothing)
				{
					currentReturns->push_back({});
					output << indent << defaultReturnMark << "\n";
					return;
				}

				if (statement.values.size() == 1)
				{
					const auto value = TranslateValues(*statement.values.front());

					currentReturns->push_back(value.types);
					output << indent << dialect.Return({ Plain(value) }) << "\n";
					return;
				}

				std::vector<ValueType> types;
				std::vector<std::string> values;

				for (size_t index = 0; index < statement.values.size(); index++)
				{
					const auto value = TranslateExpression(*statement.values[index]);

					types.push_back(RequireSingle(value, statement.line));
					values.push_back(Plain(value));
				}

				currentReturns->push_back(types);
				output << indent << dialect.Return(values) << "\n";
			}

			std::string ConditionOf(const Value& value, const int line) const
			{
				if (!value.presenceCode.empty())
					return value.presenceCode;

				const auto& type = value.Single();

				if (type.IsHandle())
					return dialect.Present(value.code);

				if (!MayBe(type, Type::Boolean))
					throw TranslationError(line, std::format("{} can't be a condition; in Lua it is always true, so compare it", DescribeType(type)));

				return value.code;
			}

			std::string TranslateCondition(const Expression& expression) { return ConditionOf(TranslateExpression(expression), expression.line); }

			std::string TranslateInteger(const Expression& expression)
			{
				const auto value = TranslateExpression(expression);

				if (value.types.empty() || !MayBe(value.Single(), Type::Integer))
					throw TranslationError(expression.line, std::format("an integer was expected, not {}", DescribeType(value.Single())));

				return Plain(value);
			}

			Value TranslateTable(const Expression& expression, const ValueType* expected)
			{
				const bool hasKeys = std::ranges::any_of(expression.keys, [](const auto& key) { return key != nullptr; });
				const bool hasOnlyNames = !expression.keys.empty() && std::ranges::all_of(expression.keys, [](const auto& key) { return key && key->kind == ExpressionKind::String; });
				const bool expectsTextKeys = expected && expected->kind == Type::Table && expected->Key().kind == Type::Text;

				if (expected && expected->kind == Type::Record && (expression.operands.empty() || hasOnlyNames))
					return TranslateRecord(expression, expected);

				if (expression.operands.empty())
				{
					auto type = expected && expected->kind == Type::Table ? *expected : ValueType::TableOf(Type::Unknown, Type::Unknown);

					if (inference.isStrict)
						type = Concrete(type);

					RegisterType(type);

					return { dialect.Table(type, {}), { type }, {}, true };
				}

				if (hasOnlyNames && !expectsTextKeys)
					return TranslateRecord(expression, nullptr);

				const auto* expectedElement = expected && expected->kind == Type::Table ? &expected->Element() : nullptr;
				const auto* expectedKey = expected && expected->kind == Type::Table ? &expected->Key() : nullptr;

				ValueType keyType = hasKeys ? Type::Unknown : Type::Integer;
				ValueType elementType = Type::Unknown;
				std::vector<std::pair<std::string, std::string>> entries;
				std::string elements;
				int64_t position = 0;
				bool isConstant = true;

				for (size_t index = 0; index < expression.operands.size(); index++)
				{
					const auto* keyExpression = expression.keys[index].get();

					Value key;

					if (keyExpression)
						key = TranslateExpression(*keyExpression, expectedKey);
					else
						key = { dialect.Integer(std::to_string(++position)), { Type::Integer }, {}, true };

					const auto value = TranslateExpression(*expression.operands[index], expectedElement);
					const auto valueType = RequireSingle(value, expression.line);
					const auto entryKeyType = RequireSingle(key, expression.line);

					if (!Compatible(keyType, entryKeyType) || !Compatible(elementType, valueType))
						throw TranslationError(expression.line, "the keys and the values of a table have to be of one kind each");

					keyType = Merge(keyType, entryKeyType);
					elementType = Merge(elementType, valueType);
					isConstant = isConstant && value.isConstant && key.isConstant;

					entries.emplace_back(Plain(key), Plain(value));
					elements += (index ? ", " : "") + Plain(value);
				}

				if (!MayBe(keyType, Type::Integer) && !MayBe(keyType, Type::Text))
					throw TranslationError(expression.line, std::format("table keys have to be integers or strings, not {}", DescribeType(keyType)));

				auto type = ValueType::TableOf(keyType, elementType);

				if (expected && expected->kind == Type::Table)
					type = Merge(*expected, type);

				if (inference.isStrict)
					type = Concrete(type);

				RegisterType(type);

				return { hasKeys ? dialect.KeyedTable(type, entries) : dialect.Table(type, elements), { type }, {}, isConstant };
			}

			Value TranslateRecord(const Expression& expression, const ValueType* expected)
			{
				ValueType type(Type::Record);
				std::vector<std::string> values;
				std::map<std::string, std::string> givenValues;

				for (size_t index = 0; index < expression.operands.size(); index++)
				{
					const auto field = FieldName(expression.keys[index]->text);

					if (givenValues.contains(field))
						throw TranslationError(expression.line, std::format("the field {} is given twice", expression.keys[index]->text));

					const ValueType* expectedField = nullptr;

					if (expected)
					{
						if (const auto found = std::ranges::find(expected->fields, field); found != expected->fields.end())
							expectedField = &expected->parts[static_cast<size_t>(found - expected->fields.begin())];
					}

					const auto value = TranslateExpression(*expression.operands[index], expectedField);

					type.fields.push_back(field);
					type.parts.push_back(RequireSingle(value, expression.line));
					givenValues.emplace(field, Plain(value));
				}

				if (expected)
					type = Merge(*expected, type);

				if (inference.isStrict)
					type = Concrete(type);

				RegisterType(type);

				for (size_t index = 0; index < type.fields.size(); index++)
				{
					const auto found = givenValues.find(type.fields[index]);

					values.push_back(found != givenValues.end() ? found->second : DefaultValue(type.parts[index]));
				}

				return { dialect.Record(type, values), { type }, {}, false };
			}

			Value TranslateExpression(const Expression& expression, const ValueType* expected = nullptr)
			{
				auto value = TranslateValues(expression, expected);

				if (value.types.size() > 1)
				{
					value.code = dialect.First(Plain(value));
					value.types.resize(1);
					value.literal.clear();
					value.isConstant = false;
				}

				return value;
			}

			Value TranslateValues(const Expression& expression, const ValueType* expected = nullptr)
			{
				switch (expression.kind)
				{
				case ExpressionKind::Nil:
					if (expected && expected->IsHandle())
						return { dialect.Null(*expected), { *expected }, {}, true };

					return { "0", { Type::Nil }, {}, true };

				case ExpressionKind::True: return { "true", { Type::Boolean }, {}, true };
				case ExpressionKind::False: return { "false", { Type::Boolean }, {}, true };
				case ExpressionKind::Integer: return { dialect.Integer(expression.text), { Type::Integer }, {}, true, dialect.HasPlainLiterals() ? expression.text : std::string() };
				case ExpressionKind::Float: throw TranslationError(expression.line, "floating point numbers aren't available in generated decryption");
				case ExpressionKind::String: return { dialect.Text(expression.text), { Type::Text }, {}, false };
				case ExpressionKind::Name: return TranslateName(expression);
				case ExpressionKind::Field:
					if (const auto module = expression.text == "Base" ? ModuleOf(*expression.operands.front()) : std::string(); !module.empty())
						return { module, { Type::Integer }, {}, false };

					if (!BuiltinOf(expression).empty())
						throw TranslationError(expression.line, std::format("{} can only be called", BuiltinPath(expression)));

					return TranslateField(expression, expression.text);

				case ExpressionKind::Index: return TranslateIndex(expression);
				case ExpressionKind::Call: return TranslateCall(expression);
				case ExpressionKind::MethodCall:
					if (expression.text == "format")
						return TranslateFormat(*expression.operands.front(), expression, 1);

					return TranslateTextCall("string." + expression.text, TranslateArguments(expression, 0), expression.line);

				case ExpressionKind::Unary: return TranslateUnary(expression);
				case ExpressionKind::Binary: return TranslateBinary(expression);
				case ExpressionKind::Function: throw TranslationError(expression.line, "functions can only be defined at the top of the script");
				case ExpressionKind::Table: return TranslateTable(expression, expected);
				}

				throw TranslationError(expression.line, "unsupported expression");
			}

			Value TranslateName(const Expression& expression) const
			{
				const auto* symbol = Find(expression.text);

				if (!symbol)
					throw TranslationError(expression.line, std::format("unknown name {}", expression.text));

				if (symbol->kind != Symbol::Kind::Variable)
					throw TranslationError(expression.line, std::format("{} can only be called", expression.text));

				const auto variable = VariableOf(*symbol);

				Value value{ dialect.Value(variable), { symbol->type }, {}, symbol->isConstant, {}, dialect.Place(variable), dialect.Borrowed(variable) };

				if (!symbol->presence.empty())
				{
					const auto presence = dialect.Value(PresenceOf(*symbol));

					value.presenceCode = symbol->type.kind == Type::Boolean ? dialect.Logical(true, presence, value.code) : presence;
				}

				return value;
			}

			Value TranslateField(const Expression& expression, const std::string& luaField)
			{
				const auto object = TranslateExpression(*expression.operands.front());
				const auto& type = object.Single();

				if (type.kind == Type::Unknown || IsEmptyTable(type))
					return { "0", { Type::Unknown }, {}, false };

				if (type.kind == Type::Table && type.Key().kind == Type::Text)
				{
					const auto key = dialect.Text(luaField);

					return { dialect.Entry(object.Place(), key), { type.Element() }, dialect.HasEntry(object.Place(), key), false };
				}

				if (type.kind != Type::Record)
					throw TranslationError(expression.line, std::format("{} has no field {}", DescribeType(type), luaField));

				const auto field = FieldName(luaField);
				const auto found = std::ranges::find(type.fields, field);

				if (found == type.fields.end())
				{
					if (!inference.isStrict)
						return { "0", { Type::Unknown }, {}, false };

					throw TranslationError(expression.line, std::format("{} has no field {}", DescribeType(type), luaField));
				}

				const auto code = dialect.Field(object.Place(), field);

				return { code, { type.parts[static_cast<size_t>(found - type.fields.begin())] }, {}, false, {}, code };
			}

			Value TranslateIndex(const Expression& expression)
			{
				const auto& keyExpression = *expression.operands.back();

				const auto table = TranslateExpression(*expression.operands.front());
				const auto& tableType = table.Single();

				if (tableType.kind == Type::Record && keyExpression.kind == ExpressionKind::String)
					return TranslateField(expression, keyExpression.text);

				if (tableType.kind == Type::Unknown || IsEmptyTable(tableType))
				{
					TranslateExpression(keyExpression);
					return { "0", { Type::Unknown }, {}, false };
				}

				if (tableType.kind != Type::Table)
					throw TranslationError(expression.line, std::format("only tables can be indexed, not {}", DescribeType(tableType)));

				const auto key = TranslateExpression(keyExpression, &tableType.Key());

				if (!Compatible(tableType.Key(), RequireSingle(key, expression.line)))
					throw TranslationError(expression.line, std::format("the keys of {} can't be {}", DescribeType(tableType), DescribeType(key.Single())));

				const auto keyCode = Plain(key);
				const auto code = dialect.Entry(table.Place(), keyCode);

				return { code, { tableType.Element() }, dialect.HasEntry(table.Place(), keyCode), false };
			}

			std::vector<Value> TranslateArguments(const Expression& call, const size_t first, const std::vector<ValueType>* expected = nullptr)
			{
				std::vector<Value> arguments;

				for (size_t index = first; index < call.operands.size(); index++)
				{
					const auto parameter = index - first;
					const auto* expectedType = expected && parameter < expected->size() ? &(*expected)[parameter] : nullptr;

					auto value = TranslateExpression(*call.operands[index], expectedType);

					RequireSingle(value, call.line);
					value.code = Plain(value);
					arguments.push_back(std::move(value));
				}

				return arguments;
			}

			std::string CallArguments(const Symbol& symbol, const std::vector<Value>& arguments, const std::string& functionName, const int line)
			{
				if (arguments.size() != symbol.parameterTypes.size())
					throw TranslationError(line, std::format("{} takes {} arguments", functionName, symbol.parameterTypes.size()));

				std::string code;

				for (size_t index = 0; index < arguments.size(); index++)
				{
					for (const auto* key : symbol.parameterKeys[index])
						Learn(key, arguments[index].Single());

					if (!Compatible(arguments[index].Single(), symbol.parameterTypes[index]))
						throw TranslationError(line, std::format("argument {} of {} has to be {}, not {}", index + 1, functionName, DescribeType(symbol.parameterTypes[index]), DescribeType(arguments[index].Single())));

					code += (index ? ", " : "") + arguments[index].code;
				}

				return code;
			}

			Value TranslateTableCall(const Expression& call, const Symbol& table, const std::string& tableName)
			{
				const auto& callee = *call.operands.front();
				const auto* keyExpression = callee.kind == ExpressionKind::Index ? callee.operands.back().get() : nullptr;
				const auto arguments = TranslateArguments(call, 1, &table.parameterTypes);

				int64_t integerKey = 0;
				const bool hasIntegerKey = keyExpression && IsLiteralInteger(*keyExpression, integerKey);
				const auto* textKey = !keyExpression ? &callee.text : keyExpression->kind == ExpressionKind::String ? &keyExpression->text : nullptr;

				const auto direct = std::ranges::find_if(table.entries, [&](const FunctionEntry& entry) { return table.keyType.kind == Type::Text ? textKey && entry.textKey == *textKey : hasIntegerKey && entry.integerKey == integerKey; });

				const auto argumentCode = CallArguments(table, arguments, tableName, call.line);

				if (direct != table.entries.end())
					return { std::format("{}({})", direct->code, argumentCode), table.returns, {}, false };

				if (!keyExpression && table.keyType.kind == Type::Text)
					throw TranslationError(call.line, std::format("{} has no function {}", tableName, callee.text));

				const auto key = keyExpression ? TranslateExpression(*keyExpression) : Value{ dialect.Text(callee.text), { Type::Text } };

				if (!Compatible(RequireSingle(key, call.line), table.keyType))
					throw TranslationError(call.line, std::format("the keys of {} are {}", tableName, table.keyType.kind == Type::Text ? "strings" : "integers"));

				return { std::format("{}({}{}{})", table.code, Plain(key), argumentCode.empty() ? "" : ", ", argumentCode), table.returns, {}, false };
			}

			Value TranslateCall(const Expression& call)
			{
				const auto& callee = *call.operands.front();

				if (const auto builtin = BuiltinOf(callee); !builtin.empty())
					return TranslateBuiltin(builtin, call);

				if ((callee.kind == ExpressionKind::Index || callee.kind == ExpressionKind::Field) && callee.operands.front()->kind == ExpressionKind::Name)
				{
					const auto& tableName = callee.operands.front()->text;

					if (const auto* table = Find(tableName); table && table->kind == Symbol::Kind::FunctionTable)
						return TranslateTableCall(call, *table, tableName);
				}

				if (callee.kind != ExpressionKind::Name)
					throw TranslationError(call.line, "only functions of the script, tables of functions and Bits, Process, math, string and table functions can be called");

				const auto* symbol = Find(callee.text);

				if (!symbol)
					throw TranslationError(call.line, std::format("unknown function {}", callee.text));

				if (symbol->kind != Symbol::Kind::Function)
					throw TranslationError(call.line, std::format("{} isn't a function", callee.text));

				if (!symbol->returnsKnown)
					throw TranslationError(call.line, std::format("{} can't call itself in generated decryption", callee.text));

				const auto arguments = TranslateArguments(call, 1, &symbol->parameterTypes);

				return { std::format("{}({})", symbol->code, CallArguments(*symbol, arguments, callee.text, call.line)), symbol->returns, {}, false };
			}

			Value TranslateBuiltin(const std::string& builtin, const Expression& call)
			{
				if (builtin == "Log" || builtin == "print")
					throw TranslationError(call.line, std::format("{} can only be a statement", builtin));

				if (builtin == "ipairs" || builtin == "pairs")
					throw TranslationError(call.line, std::format("{} can only be used in a for loop", builtin));

				if (builtin == "error")
					throw TranslationError(call.line, "error can only be a statement");

				if (!IsKnownBuiltin(builtin))
					throw TranslationError(call.line, std::format("{} isn't available in generated decryption", builtin));

				if (builtin == "string.format")
				{
					if (call.operands.size() < 2)
						throw TranslationError(call.line, "string.format needs a format");

					return TranslateFormat(*call.operands[1], call, 2);
				}

				const auto arguments = TranslateArguments(call, 1);

				if (builtin.starts_with("string.") || builtin.starts_with("table."))
					return TranslateTextCall(builtin, arguments, call.line);

				const auto expectArguments = [&](const size_t minimum, const size_t maximum)
				{
					if (arguments.size() < minimum || arguments.size() > maximum)
						throw TranslationError(call.line, minimum == maximum ? std::format("{} takes {} arguments", builtin, minimum) : std::format("{} takes {} to {} arguments", builtin, minimum, maximum));

					for (const auto& argument : arguments)
					{
						if (!MayBe(argument.Single(), Type::Integer))
							throw TranslationError(call.line, std::format("{} takes integers", builtin));
					}
				};

				const auto width = [&builtin](const std::string_view prefix) { return builtin.substr(prefix.size()); };

				const bool allConstant = std::ranges::all_of(arguments, &Value::isConstant);

				if (builtin == "tostring")
				{
					if (arguments.size() != 1)
						throw TranslationError(call.line, "tostring takes 1 argument");

					return { TextOf(arguments.front(), call.line), { Type::Text }, {}, false };
				}

				if (builtin == "Hex")
				{
					expectArguments(1, 2);

					const auto digits = FormatInteger(arguments[0].code, formatZero, arguments.size() > 1 ? arguments[1].code : dialect.Zero(), dialect.AllBits(), 'X');

					return { dialect.Joined(dialect.Text("0x"), digits), { Type::Text }, {}, false };
				}

				if (builtin == "Process.ReadString" || builtin == "Process.ReadWideString")
				{
					expectArguments(1, 2);

					const auto maximum = arguments.size() > 1 ? arguments[1].code : dialect.Integer("256");
					const auto wide = builtin == "Process.ReadWideString" ? "true" : "false";

					return { dialect.Helper("ReadText", std::format("{}, {}, {}", arguments[0].code, maximum, wide)), { Type::Text }, {}, false };
				}

				if (builtin.starts_with("Bits.Rol") || builtin.starts_with("Bits.Ror"))
				{
					expectArguments(2, 2);

					const auto function = builtin.starts_with("Bits.Rol") ? "RotateLeft" : "RotateRight";

					return { dialect.SizedHelper(function, width("Bits.Rol"), arguments[0].code + ", " + arguments[1].code), { Type::Integer }, {}, allConstant };
				}

				if (builtin.starts_with("Bits.Bswap"))
				{
					expectArguments(1, 1);

					return { dialect.SizedHelper("ByteSwap", width("Bits.Bswap"), arguments[0].code), { Type::Integer }, {}, allConstant };
				}

				if (builtin == "Bits.Clmul" || builtin == "Bits.ClmulHigh")
				{
					expectArguments(2, 2);

					const auto function = builtin == "Bits.Clmul" ? "CarrylessMultiply" : "CarrylessMultiplyHigh";

					return { dialect.Helper(function, arguments[0].code + ", " + arguments[1].code), { Type::Integer }, {}, allConstant };
				}

				if (builtin == "math.min" || builtin == "math.max")
				{
					expectArguments(2, 2);

					const auto function = builtin == "math.min" ? "MinimumInteger" : "MaximumInteger";

					return { dialect.Helper(function, arguments[0].code + ", " + arguments[1].code), { Type::Integer }, {}, allConstant };
				}

				if (builtin == "Process.Base")
				{
					expectArguments(0, 0);

					return { dialect.ModuleBase(nullptr), { Type::Integer }, {}, false };
				}

				expectArguments(1, 1);

				if (builtin == "Process.ReadPointer" && pointerSize == 4)
					return { dialect.Read("32", false, arguments[0].code), { Type::Integer }, {}, false };

				if (builtin == "Process.ReadPointer" || builtin == "Process.ReadU64")
					return { dialect.Read("64", false, arguments[0].code), { Type::Integer }, {}, false };

				const bool isSigned = builtin.starts_with("Process.ReadI");
				const auto bits = builtin.substr(std::string_view("Process.ReadU").size());

				return { dialect.Read(bits, isSigned, arguments[0].code), { Type::Integer }, {}, false };
			}

			[[nodiscard]] std::string TextOf(const Value& value, const int line) const
			{
				switch (value.Single().kind)
				{
				case Type::Integer: return dialect.IntegerText(Plain(value));
				case Type::Text:
				case Type::Unknown: return value.code;
				case Type::Boolean: return dialect.Chosen(Type::Text, value.code, dialect.Text("true"), dialect.Text("false"));
				default: throw TranslationError(line, std::format("{} can't become a string in generated decryption", DescribeType(value.Single())));
				}
			}

			[[nodiscard]] std::string FormatInteger(const std::string& value, const uint64_t flags, const std::string& width, const std::string& precision, const char conversion) const
			{
				const auto arguments = std::format("{}, {}, {}, {}, {}", value, dialect.Integer(std::to_string(flags)), width, precision, dialect.Integer(std::to_string(static_cast<int>(conversion))));

				return dialect.Helper("FormatInteger", arguments);
			}

			Value TranslateFormat(const Expression& formatExpression, const Expression& call, const size_t firstArgument)
			{
				if (formatExpression.kind != ExpressionKind::String)
					throw TranslationError(call.line, "the format of string.format has to be a string literal in generated decryption");

				const auto& format = formatExpression.text;
				const auto arguments = TranslateArguments(call, firstArgument);

				std::vector<std::string> pieces;
				std::string literal;
				size_t argumentIndex = 0;

				const auto flushLiteral = [&]()
				{
					if (!literal.empty())
						pieces.push_back(dialect.Text(literal));

					literal.clear();
				};

				for (size_t index = 0; index < format.size(); index++)
				{
					if (format[index] != '%')
					{
						literal += format[index];
						continue;
					}

					if (++index >= format.size())
						throw TranslationError(call.line, "the format ends with a lone '%'");

					if (format[index] == '%')
					{
						literal += '%';
						continue;
					}

					uint64_t flags = 0;

					for (; index < format.size(); index++)
					{
						const auto flag = format[index];
						const uint64_t bit = flag == '-' ? formatLeft : flag == '0' ? formatZero : flag == '+' ? formatPlus : flag == ' ' ? formatSpace : flag == '#' ? formatAlternate : 0;

						if (!bit)
							break;

						flags |= bit;
					}

					int width = 0;
					int precision = -1;

					for (int digits = 0; index < format.size() && format[index] >= '0' && format[index] <= '9'; index++, digits++)
					{
						if (digits == 2)
							throw TranslationError(call.line, "the width in a format has at most 2 digits");

						width = width * 10 + (format[index] - '0');
					}

					if (index < format.size() && format[index] == '.')
					{
						precision = 0;

						for (int digits = 0; ++index < format.size() && format[index] >= '0' && format[index] <= '9'; digits++)
						{
							if (digits == 2)
								throw TranslationError(call.line, "the precision in a format has at most 2 digits");

							precision = precision * 10 + (format[index] - '0');
						}
					}

					if (index >= format.size())
						throw TranslationError(call.line, "the format ends inside a conversion");

					const auto conversion = format[index];

					if (std::string_view("aAeEfFgG").contains(conversion))
						throw TranslationError(call.line, std::format("'%{}' formats a floating point number, which generated decryption doesn't have", conversion));

					if (!std::string_view("cdiouxXsq").contains(conversion))
						throw TranslationError(call.line, std::format("'%{}' isn't a conversion of string.format", conversion));

					if (argumentIndex >= arguments.size())
						throw TranslationError(call.line, std::format("the format needs more than {} arguments", arguments.size()));

					const auto& argument = arguments[argumentIndex++];
					const auto& type = argument.Single();

					const auto widthCode = dialect.Integer(std::to_string(width));
					const auto precisionCode = precision < 0 ? dialect.AllBits() : dialect.Integer(std::to_string(precision));

					flushLiteral();

					if (conversion == 's')
					{
						const auto text = TextOf(argument, call.line);
						const bool isPlain = width == 0 && precision < 0;

						pieces.push_back(isPlain ? text : dialect.Helper("FormatText", std::format("{}, {}, {}, {}", dialect.Borrowed(text), dialect.Integer(std::to_string(flags)), widthCode, precisionCode)));
						continue;
					}

					if (conversion == 'q')
					{
						if (MayBe(type, Type::Text) && type.kind != Type::Unknown)
						{
							pieces.push_back(dialect.Helper("QuoteText", dialect.Borrowed(argument.code)));
							continue;
						}

						if (!MayBe(type, Type::Integer))
							throw TranslationError(call.line, std::format("'%q' takes a string or an integer, not {}", DescribeType(type)));

						const auto isSmallest = dialect.Equal(Type::Integer, argument.code, dialect.Integer("0x8000000000000000"), true);

						pieces.push_back(dialect.Chosen(Type::Text, isSmallest, dialect.Text("0x8000000000000000"), FormatInteger(argument.code, 0, dialect.Zero(), dialect.AllBits(), 'd')));
						continue;
					}

					if (!MayBe(type, Type::Integer))
						throw TranslationError(call.line, std::format("'%{}' takes an integer, not {}", conversion, DescribeType(type)));

					pieces.push_back(FormatInteger(argument.code, flags, widthCode, precisionCode, conversion));
				}

				flushLiteral();

				if (pieces.empty())
					return { dialect.Text({}), { Type::Text }, {}, false };

				auto code = pieces.front();

				for (size_t index = 1; index < pieces.size(); index++)
					code = dialect.Joined(code, pieces[index]);

				return { code, { Type::Text }, {}, false };
			}

			[[nodiscard]] std::string BorrowedCode(const Value& value) const { return value.borrowed.empty() ? dialect.Borrowed(value.code) : value.borrowed; }

			Value TranslateTextCall(const std::string& function, const std::vector<Value>& arguments, const int line) const
			{
				const auto expectArguments = [&](const ValueType& firstType, const ValueType& otherType, const size_t minimum, const size_t maximum)
				{
					if (arguments.size() < minimum || arguments.size() > maximum)
						throw TranslationError(
							line, minimum == maximum ? std::format("{} takes {} arguments in generated decryption", function, minimum) : std::format("{} takes {} to {} arguments in generated decryption", function, minimum, maximum));

					for (size_t index = 0; index < arguments.size(); index++)
					{
						const auto& expected = index == 0 ? firstType : otherType;

						if (!Compatible(arguments[index].Single(), expected))
							throw TranslationError(line, std::format("argument {} of {} has to be {}, not {}", index + 1, function, DescribeType(expected), DescribeType(arguments[index].Single())));
					}
				};

				if (function == "string.char")
				{
					std::string characters;

					for (const auto& argument : arguments)
					{
						if (!MayBe(argument.Single(), Type::Integer))
							throw TranslationError(line, "string.char takes integers");

						characters += (characters.empty() ? "" : ", ") + argument.code;
					}

					return { dialect.Characters(characters), { Type::Text }, {}, false };
				}

				if (function == "string.byte")
				{
					expectArguments(Type::Text, Type::Integer, 1, 2);

					return { dialect.Helper("TextByte", BorrowedCode(arguments[0]) + ", " + (arguments.size() > 1 ? arguments[1].code : dialect.Integer("1"))), { Type::Integer }, {}, false };
				}

				if (function == "string.sub")
				{
					expectArguments(Type::Text, Type::Integer, 2, 3);

					return { dialect.Helper("TextPart", BorrowedCode(arguments[0]) + ", " + arguments[1].code + ", " + (arguments.size() > 2 ? arguments[2].code : dialect.AllBits())), { Type::Text }, {}, false };
				}

				if (function == "string.len")
				{
					expectArguments(Type::Text, Type::Integer, 1, 1);

					return { dialect.TextLength("(" + BorrowedCode(arguments[0]) + ")"), { Type::Integer }, {}, false };
				}

				if (function == "table.concat")
				{
					expectArguments(ValueType::TableOf(Type::Integer, Type::Text), Type::Text, 1, 2);

					return { dialect.Helper("JoinText", BorrowedCode(arguments[0]) + ", " + (arguments.size() > 1 ? BorrowedCode(arguments[1]) : dialect.Borrowed(dialect.Text({})))), { Type::Text }, {}, false };
				}

				throw TranslationError(line, std::format("{} isn't available in generated decryption", function));
			}

			Value TranslateUnary(const Expression& expression)
			{
				const auto& operation = expression.text;

				if (operation == "not")
					return { dialect.Not(TranslateCondition(*expression.operands.front())), { Type::Boolean }, {}, false };

				if (operation == "#")
				{
					const auto value = TranslateExpression(*expression.operands.front());
					const auto& type = value.Single();

					if (type.kind == Type::Table)
						return { type.Key().kind == Type::Text ? dialect.Zero() : dialect.TableLength(value.Place()), { Type::Integer }, {}, false };

					if (type.kind == Type::Unknown)
						return { "0", { Type::Integer }, {}, false };

					if (type.kind != Type::Text)
						throw TranslationError(expression.line, std::format("'#' needs a string or a table, not {}", DescribeType(type)));

					return { dialect.TextLength(value.Place()), { Type::Integer }, {}, false };
				}

				const auto operand = TranslateExpression(*expression.operands.front());

				if (!MayBe(operand.Single(), Type::Integer))
					throw TranslationError(expression.line, std::format("'{}' needs an integer", operation));

				if (operation == "-")
					return { dialect.Negated(operand.code, operand.isConstant), { Type::Integer }, {}, operand.isConstant };

				return { dialect.Inverted(operand.code), { Type::Integer }, {}, operand.isConstant };
			}

			static bool IsShiftLiteral(const Expression& expression) { return expression.kind == ExpressionKind::Integer && expression.integer >= 0 && expression.integer < 64; }

			Value TranslateLogical(const Expression& expression)
			{
				const auto& operation = expression.text;
				const auto& leftExpression = *expression.operands[0];

				if (operation == "or" && leftExpression.kind == ExpressionKind::Binary && leftExpression.text == "and")
				{
					const auto condition = TranslateExpression(*leftExpression.operands[0]);
					const auto whenTrue = TranslateExpression(*leftExpression.operands[1]);
					const auto whenFalse = TranslateExpression(*expression.operands[1], &whenTrue.Single());

					const bool allBoolean = condition.Single().kind == Type::Boolean && whenTrue.Single().kind == Type::Boolean && whenFalse.Single().kind == Type::Boolean;

					if (!allBoolean)
					{
						if (!Compatible(whenTrue.Single(), whenFalse.Single()))
							throw TranslationError(expression.line, "both results of 'a and b or c' have to be the same kind");

						const auto type = Merge(whenTrue.Single(), whenFalse.Single());

						return { dialect.Chosen(type, ConditionOf(condition, expression.line), whenTrue.code, whenFalse.code), { type }, {}, condition.isConstant && whenTrue.isConstant && whenFalse.isConstant };
					}
				}

				if (operation == "or")
				{
					const auto left = TranslateExpression(leftExpression);
					const auto& leftType = left.Single();

					if (leftType.kind != Type::Boolean && leftType.kind != Type::Unknown)
					{
						const auto right = TranslateExpression(*expression.operands[1], &leftType);

						if (!Compatible(leftType, right.Single()))
							throw TranslationError(expression.line, "both sides of 'a or b' have to be the same kind");

						if (left.presenceCode.empty() && !leftType.IsHandle())
							return left;

						const auto type = Merge(leftType, right.Single());

						return { dialect.Chosen(type, ConditionOf(left, expression.line), left.code, right.code), { type }, {}, false };
					}
				}

				const auto left = TranslateCondition(*expression.operands[0]);
				const auto right = TranslateCondition(*expression.operands[1]);

				return { dialect.Logical(operation == "and", left, right), { Type::Boolean }, {}, false };
			}

			Value TranslateComparison(const Expression& expression)
			{
				const auto& operation = expression.text;

				const auto left = TranslateExpression(*expression.operands[0]);
				const auto right = TranslateExpression(*expression.operands[1]);

				const auto& leftType = left.Single();
				const auto& rightType = right.Single();

				if (operation == "==" || operation == "~=")
				{
					const bool equal = operation == "==";

					if (leftType.kind == Type::Nil || rightType.kind == Type::Nil)
					{
						const auto& other = leftType.kind == Type::Nil ? right : left;

						if (other.Single().kind == Type::Unknown)
							return { "true", { Type::Boolean }, {}, false };

						if (other.presenceCode.empty() && !other.Single().IsHandle())
							throw TranslationError(expression.line, "only table entries, tables and variables that can be nil can be compared with nil");

						const auto presence = other.presenceCode.empty() ? dialect.Present(other.code) : other.presenceCode;

						return { equal ? dialect.Not(presence) : presence, { Type::Boolean }, {}, false };
					}

					if (leftType.kind == Type::Unknown || rightType.kind == Type::Unknown)
						return { "true", { Type::Boolean }, {}, false };

					if (leftType != rightType || leftType.IsHandle())
						throw TranslationError(expression.line, "only integers, booleans or strings of the same kind can be compared");

					return { dialect.Equal(leftType.kind, Operand(left, right), Operand(right, left), equal), { Type::Boolean }, {}, left.isConstant && right.isConstant };
				}

				if (!MayBe(leftType, Type::Integer) || !MayBe(rightType, Type::Integer))
					throw TranslationError(expression.line, std::format("'{}' compares integers", operation));

				return { dialect.Compared(operation, Plain(left), Plain(right)), { Type::Boolean }, {}, left.isConstant && right.isConstant };
			}

			[[nodiscard]] std::string JoinedOperand(const Value& value, const int line) const
			{
				if (value.Single().kind == Type::Integer)
					return dialect.IntegerText(Plain(value));

				if (!MayBe(value.Single(), Type::Text))
					throw TranslationError(line, std::format("'..' needs strings or integers, not {}", DescribeType(value.Single())));

				return value.code;
			}

			Value TranslateBinary(const Expression& expression)
			{
				const auto& operation = expression.text;

				if (operation == "and" || operation == "or")
					return TranslateLogical(expression);

				if (operation == "==" || operation == "~=" || operation == "<" || operation == "<=" || operation == ">" || operation == ">=")
					return TranslateComparison(expression);

				if (operation == "/" || operation == "^")
					throw TranslationError(expression.line, std::format("'{}' gives a floating point number; use '//' for integer division", operation));

				const auto left = TranslateExpression(*expression.operands[0]);
				const auto right = TranslateExpression(*expression.operands[1]);

				if (operation == "..")
					return { dialect.Joined(JoinedOperand(left, expression.line), JoinedOperand(right, expression.line)), { Type::Text }, {}, false };

				if (!MayBe(left.Single(), Type::Integer) || !MayBe(right.Single(), Type::Integer))
					throw TranslationError(expression.line, std::format("'{}' needs integers", operation));

				const bool isConstant = left.isConstant && right.isConstant;

				if (operation == "<<" || operation == ">>")
				{
					if (IsShiftLiteral(*expression.operands[1]))
						return { dialect.Shifted(left.code, operation, expression.operands[1]->integer), { Type::Integer }, {}, isConstant };

					return { dialect.Helper(operation == "<<" ? "ShiftLeft" : "ShiftRight", Plain(left) + ", " + Plain(right)), { Type::Integer }, {}, isConstant };
				}

				if (operation == "//")
					return { dialect.Helper("FloorDivide", Plain(left) + ", " + Plain(right)), { Type::Integer }, {}, isConstant };

				if (operation == "%")
					return { dialect.Helper("FloorModulo", Plain(left) + ", " + Plain(right)), { Type::Integer }, {}, isConstant };

				static const std::map<std::string, char> operators{
					{ "+", '+' },
					{ "-", '-' },
					{ "*", '*' },
					{ "&", '&' },
					{ "|", '|' },
					{ "~", '^' },
				};

				const auto found = operators.find(operation);

				if (found == operators.end())
					throw TranslationError(expression.line, std::format("'{}' isn't available in generated decryption", operation));

				return { dialect.Arithmetic(found->second, Operand(left, right), Operand(right, left), isConstant), { Type::Integer }, {}, isConstant };
			}
		};

	}

	std::string_view HelperIncludes()
	{
		return "#include <algorithm>\n#include <array>\n#include <bit>\n#include <cstdint>\n#include <initializer_list>\n#include <memory>\n#include <string>\n#include <tuple>\n#include <type_traits>\n#include <unordered_map>\n#include <utility>\n#include <vector>\n";
	}

	std::string_view HelperFunctions()
	{
		return CppDialect().HelperFunctions();
	}

	std::string_view HelperFunctions(const Language language)
	{
		return DialectOf(language).HelperFunctions();
	}

	std::expected<Code, std::string> Translate(const std::string_view source, const Options& options)
	{
		const auto chunk = LuaSyntax::Parse(source);

		if (!chunk)
			return std::unexpected(chunk.error());

		Inference inference;

		for (int pass = 0; pass < maximumPasses; pass++)
		{
			inference.hasChanged = false;

			try
			{
				auto code = Translator(options, inference).Run(*chunk);

				if (inference.hasChanged)
					continue;

				if (inference.isStrict)
					return code;

				inference.isStrict = true;
			}
			catch (const std::exception& error)
			{
				if (!inference.hasChanged)
					return std::unexpected(std::string(error.what()));
			}
		}

		return std::unexpected(std::string("the kinds of the script's values can't be found out"));
	}

	std::vector<std::string> HookNames(const std::string_view source)
	{
		const auto chunk = LuaSyntax::Parse(source);
		std::vector<std::string> names;

		if (!chunk)
			return names;

		for (const auto& statement : *chunk)
		{
			if (statement->kind == StatementKind::Assign && statement->targets.size() == 1 && IsTableEntry(*statement->targets.front(), decryptTableName))
				names.push_back(HookName(*statement->targets.front()));
		}

		return names;
	}
}
