#include "Core/Lua/DecryptionTranslator.hpp"

#include "Core/Lua/DecryptionDialect.hpp"
#include "Core/Lua/LuaSyntax.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <functional>
#include <map>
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

		struct Value
		{
			std::string code;
			std::vector<Type> types;
			std::string presenceCode;
			bool isConstant = false;
			std::string literal;
			std::string place;
			std::string borrowed;

			[[nodiscard]] const std::string& Place() const { return place.empty() ? code : place; }

			[[nodiscard]] Type Single() const { return types.empty() ? Type::Nil : types.front(); }
		};

		struct Symbol
		{
			enum class Kind
			{
				Variable,
				Function,
				Builtin,
				Module,
			};

			Kind kind = Kind::Variable;
			Type type = Type::Integer;
			std::string code;
			std::string builtin;
			std::vector<Type> returns;
			std::vector<Type> parameterTypes;
			bool returnsKnown = true;
			bool isConstant = false;
			bool isShared = false;
		};

		class TranslationError : public std::runtime_error
		{
		public:
			TranslationError(const int line, const std::string& message) : std::runtime_error(std::format("line {}: {}", line, message)) {}
		};

		bool IsTable(const Type type)
		{
			return type == Type::Table || type == Type::TextTable;
		}

		Type ElementType(const Type tableType)
		{
			return tableType == Type::TextTable ? Type::Text : Type::Integer;
		}

		std::string DescribeType(const Type type)
		{
			switch (type)
			{
			case Type::Integer: return "an integer";
			case Type::Boolean: return "a boolean";
			case Type::Text: return "a string";
			case Type::Table: return "a table";
			case Type::TextTable: return "a table of strings";
			case Type::Nil: return "nil";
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

			return std::ranges::any_of(expression.operands, [&matches](const auto& operand) { return AnyExpression(*operand, matches); });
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
			for (const auto& statement : block)
			{
				if (statement->kind == StatementKind::Assign)
				{
					for (const auto& target : statement->targets)
					{
						if (target->kind == ExpressionKind::Name)
							assignedNames.insert(target->text);
					}
				}

				for (const auto& nested : statement->blocks)
					CollectAssignedNames(nested, assignedNames);

				for (const auto& value : statement->values)
				{
					if (value->kind == ExpressionKind::Function)
						CollectAssignedNames(value->function->blocks.front(), assignedNames);
				}
			}
		}

		class Translator
		{
		public:
			explicit Translator(const Options& options) : options(options), dialect(DialectOf(options.language)), pointerSize(options.pointerSize) {}

			Code Run(const Block& chunk)
			{
				CollectAssignedNames(chunk, assignedNames);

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

				Code code;
				code.source = moduleCode.str();
				code.source += (code.source.empty() ? "" : "\n") + dialect.Function("InitializeScript", {}, {}, initializeCode.str());
				code.hooks = std::move(definedHooks);
				code.fieldHooks = std::move(fieldHooks);

				return code;
			}

		private:
			const Options& options;
			const Dialect& dialect;
			int pointerSize = 8;
			std::vector<std::string> fieldHooks;
			std::set<std::string> assignedNames;
			std::vector<std::string> scriptHooks;
			std::vector<std::unordered_map<std::string, Symbol>> scopes;
			std::set<std::string> moduleNames;
			std::set<std::string> functionNames;
			std::vector<std::string> definedHooks;
			std::ostringstream moduleCode;
			std::ostringstream initializeCode;
			std::vector<std::vector<Type>>* currentReturns = nullptr;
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

					if (!symbol && (expression.text == "Log" || expression.text == "print" || expression.text == "error"))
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
					"math.min",
					"math.max",
					"string.byte",
					"string.char",
					"string.len",
					"string.sub",
					"table.concat",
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
						if (symbol->parameterTypes[index] == Type::Text && IsName(*operands[index + 1], parameterName))
							return true;
					}

					return false;
				});
			}

			Value TranslateLocalValue(const std::string& name, const Expression& expression)
			{
				if (expression.kind == ExpressionKind::Table && expression.operands.empty())
					return EmptyTable(IsJoined(name) ? Type::TextTable : Type::Table);

				return TranslateExpression(expression);
			}

			[[nodiscard]] Value EmptyTable(const Type type) const { return { dialect.Table(type, {}), { type }, {}, true }; }

			[[nodiscard]] static Variable VariableOf(const Symbol& symbol) { return { symbol.code, symbol.type, symbol.isShared, symbol.isConstant }; }

			void TranslateTopLevel(const Statement& statement)
			{
				switch (statement.kind)
				{
				case StatementKind::Local: TranslateModuleLocal(statement); return;

				case StatementKind::Function: TranslateHelperFunction(statement.names.front(), statement, 1, statement.line); return;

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

			void TranslateModuleLocal(const Statement& statement)
			{
				if (statement.values.size() == 1 && statement.names.size() > 1)
				{
					const auto value = TranslateValues(*statement.values.front());

					if (value.types.size() < statement.names.size())
						throw TranslationError(statement.line, "the call doesn't return enough values for these names");

					std::vector<Variable> variables;

					for (size_t index = 0; index < statement.names.size(); index++)
					{
						Symbol symbol;
						symbol.type = value.types[index];
						symbol.code = DeclareName(statement.names[index]);
						symbol.isShared = true;

						Bind(statement.names[index], symbol);

						BeginDeclaration(statement);
						moduleCode << "\t" << dialect.SharedVariable(VariableOf(symbol)) << "\n";

						variables.push_back(VariableOf(symbol));
					}

					BeginInitializeStatement(statement);
					initializeCode << "\t\t" << dialect.AssignedTogether(variables, Plain(value), value.types.size()) << "\n";
					return;
				}

				if (statement.values.size() > statement.names.size())
					throw TranslationError(statement.line, "there are more values than names");

				for (size_t index = 0; index < statement.names.size(); index++)
				{
					const auto& name = statement.names[index];

					if (index >= statement.values.size())
					{
						Symbol symbol;
						symbol.code = DeclareName(name);
						symbol.isShared = true;

						Bind(name, symbol);

						BeginDeclaration(statement);
						moduleCode << "\t" << dialect.SharedInteger(VariableOf(symbol)) << "\n";
						continue;
					}

					const auto& valueExpression = *statement.values[index];

					if (valueExpression.kind == ExpressionKind::Function)
					{
						TranslateHelperFunction(name, *valueExpression.function, 0, valueExpression.line);
						continue;
					}

					if (const auto builtin = BuiltinOf(valueExpression); !builtin.empty())
					{
						if (!IsKnownBuiltin(builtin))
							throw TranslationError(statement.line, std::format("{} isn't available in generated decryption", builtin));

						Symbol symbol;
						symbol.kind = Symbol::Kind::Builtin;
						symbol.builtin = builtin;

						Bind(name, symbol);
						continue;
					}

					if (const auto module = ModuleOf(valueExpression); !module.empty())
					{
						Symbol symbol;
						symbol.kind = Symbol::Kind::Module;
						symbol.code = module;

						Bind(name, symbol);
						continue;
					}

					const auto value = TranslateLocalValue(name, valueExpression);
					const auto type = RequireSingle(value, statement.line);
					const auto code = DeclareName(name);
					const bool isConstant = value.isConstant && !assignedNames.contains(name) && !IsTable(type);

					Symbol symbol;
					symbol.type = type;
					symbol.code = code;
					symbol.isConstant = isConstant;
					symbol.isShared = !isConstant;

					Bind(name, symbol);

					BeginDeclaration(statement);

					if (isConstant)
					{
						moduleCode << "\t" << dialect.Constant(VariableOf(symbol), Plain(value)) << "\n";
						continue;
					}

					moduleCode << "\t" << dialect.SharedVariable(VariableOf(symbol)) << "\n";

					BeginInitializeStatement(statement);
					initializeCode << "\t\t" << dialect.Assigned(VariableOf(symbol), Plain(value)) << "\n";
				}
			}

			Type RequireSingle(const Value& value, const int line) const
			{
				if (value.types.size() != 1 || value.Single() == Type::Nil)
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

				if (hook.isField)
					fieldHooks.push_back(hookName);

				if (std::ranges::contains(definedHooks, hookName))
					throw TranslationError(statement.line, std::format("{} is defined twice", hookName));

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

				std::vector<std::vector<Type>> returns;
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
					if (returnTypes.size() != 1 || returnTypes.front() != hook.returnType)
						throw TranslationError(function.line, std::format("{} has to return {}", hookName, hook.returnType == Type::Text ? "one string" : "one integer"));
				}

				BeginFunction();
				auto code = rawValue + body.str();

				if (!EndsWithReturn(function.blocks.front()))
					code += std::format("\n\t\t{}\n", dialect.Return({ hookInput.empty() ? firstParameter : hookInput }));

				moduleCode << dialect.Function(hook.functionName, signature, { hook.returnType }, code);

				scopes.pop_back();
				currentReturns = nullptr;
				currentBody = enclosingBody;
				insideFunction = false;
				hookInput.clear();
				hookReturnType.reset();

				definedHooks.push_back(hookName);
			}

			void TranslateHelperFunction(const std::string& luaName, const Statement& function, const size_t firstParameter, const int line)
			{
				if (insideFunction)
					throw TranslationError(line, "functions can only be defined at the top of the script");

				const auto functionCode = DeclareName(luaName);

				Symbol functionSymbol;
				functionSymbol.kind = Symbol::Kind::Function;
				functionSymbol.code = dialect.FunctionName(functionCode);

				for (size_t index = firstParameter; index < function.names.size(); index++)
					functionSymbol.parameterTypes.push_back(IsUsedAsText(function.blocks.front(), function.names[index]) ? Type::Text : Type::Integer);

				functionSymbol.returnsKnown = false;

				Bind(luaName, functionSymbol);

				insideFunction = true;
				functionNames.clear();
				scopes.emplace_back();

				std::vector<Parameter> signature;

				for (size_t index = firstParameter; index < function.names.size(); index++)
				{
					const auto code = DeclareName(function.names[index]);
					const auto type = functionSymbol.parameterTypes[index - firstParameter];

					Symbol symbol;
					symbol.type = type;
					symbol.code = code;

					if (function.names[index] != "_")
						Bind(function.names[index], symbol);

					signature.push_back({ code, type, UsesName(function.blocks.front(), function.names[index]) });
				}

				std::vector<std::vector<Type>> returns;
				currentReturns = &returns;

				const auto* enclosingBody = std::exchange(currentBody, &function.blocks.front());

				std::ostringstream body;
				TranslateBlock(function.blocks.front(), body, 2);

				std::vector<Type> returnTypes;

				for (const auto& types : returns)
				{
					if (types.empty())
						continue;

					if (!returnTypes.empty() && returnTypes != types)
						throw TranslationError(line, std::format("{} returns different kinds of values", luaName));

					returnTypes = types;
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

				case StatementKind::Do:
					output << dialect.Do(indent);
					TranslateBlock(statement.blocks.front(), output, depth + 1);
					output << dialect.End(indent);
					return;

				case StatementKind::Return: TranslateReturn(statement, output, depth); return;

				case StatementKind::Break: output << indent << dialect.Break() << "\n"; return;

				case StatementKind::Function: throw TranslationError(statement.line, "functions can only be defined at the top of the script");

				case StatementKind::GenericFor: throw TranslationError(statement.line, "generic for loops aren't available in generated decryption; use a numeric for loop");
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

						symbols.emplace_back(statement.names[index], symbol);
					}

					output << indent << dialect.DeclaredTogether(variables, Plain(value)) << "\n";

					for (auto& [luaName, symbol] : symbols)
						Bind(luaName, symbol);

					return;
				}

				if (statement.values.size() > statement.names.size())
					throw TranslationError(statement.line, "there are more values than names");

				std::vector<std::pair<std::string, Symbol>> symbols;

				for (size_t index = 0; index < statement.names.size(); index++)
				{
					const auto& name = statement.names[index];

					if (index >= statement.values.size())
					{
						const auto code = DeclareName(name);

						Symbol symbol;
						symbol.code = code;

						symbols.emplace_back(name, symbol);
						output << indent << dialect.Declared(VariableOf(symbol), dialect.Zero()) << "\n";
						continue;
					}

					const auto& valueExpression = *statement.values[index];

					if (valueExpression.kind == ExpressionKind::Function)
						throw TranslationError(statement.line, "functions can only be defined at the top of the script");

					if (const auto builtin = BuiltinOf(valueExpression); !builtin.empty())
					{
						if (!IsKnownBuiltin(builtin))
							throw TranslationError(statement.line, std::format("{} isn't available in generated decryption", builtin));

						Symbol symbol;
						symbol.kind = Symbol::Kind::Builtin;
						symbol.builtin = builtin;

						symbols.emplace_back(name, symbol);
						continue;
					}

					if (const auto module = ModuleOf(valueExpression); !module.empty())
					{
						Symbol symbol;
						symbol.kind = Symbol::Kind::Module;
						symbol.code = module;

						symbols.emplace_back(name, symbol);
						continue;
					}

					const auto value = TranslateLocalValue(name, valueExpression);
					const auto type = RequireSingle(value, statement.line);
					const auto code = DeclareName(name);

					Symbol symbol;
					symbol.type = type;
					symbol.code = code;

					symbols.emplace_back(name, symbol);
					output << indent << dialect.Declared(VariableOf(symbol), Plain(value)) << "\n";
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

					for (size_t index = 0; index < statement.targets.size(); index++)
					{
						const auto& target = *statement.targets[index];

						if (target.kind != ExpressionKind::Name)
							throw TranslationError(statement.line, "only names can be assigned together");

						const auto* symbol = Find(target.text);

						if (!symbol || symbol->kind != Symbol::Kind::Variable || symbol->type != value.types[index])
							throw TranslationError(statement.line, std::format("{} can't take {}", target.text, DescribeType(value.types[index])));

						variables.push_back(VariableOf(*symbol));
					}

					output << indent << dialect.AssignedTogether(variables, Plain(value), value.types.size()) << "\n";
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
					const auto* symbol = Find(target.text);

					if (!symbol || symbol->kind != Symbol::Kind::Variable)
						throw TranslationError(statement.line, std::format("{} has to be declared with local first", target.text));

					if (valueExpression.kind == ExpressionKind::Table)
					{
						if (!IsTable(symbol->type))
							throw TranslationError(statement.line, std::format("{} isn't a table", target.text));

						const auto table = valueExpression.operands.empty() ? EmptyTable(symbol->type) : TranslateTable(valueExpression);

						if (table.Single() != symbol->type)
							throw TranslationError(statement.line, std::format("{} is {} and can't take {}", target.text, DescribeType(symbol->type), DescribeType(table.Single())));

						output << indent << dialect.Assigned(VariableOf(*symbol), table.code) << "\n";
						return;
					}

					const auto value = TranslateExpression(valueExpression);

					if (RequireSingle(value, statement.line) != symbol->type)
						throw TranslationError(statement.line, std::format("{} is {} and can't take {}", target.text, DescribeType(symbol->type), DescribeType(value.Single())));

					output << indent << dialect.Assigned(VariableOf(*symbol), Plain(value)) << "\n";
					return;
				}

				if (target.kind == ExpressionKind::Index)
				{
					const auto table = TranslateExpression(*target.operands.front());

					if (!IsTable(table.Single()))
						throw TranslationError(statement.line, "only tables can be indexed");

					const auto key = TranslateInteger(*target.operands.back());

					if (valueExpression.kind == ExpressionKind::Nil)
					{
						output << indent << dialect.EntryErased(table.Place(), key) << "\n";
						return;
					}

					const auto value = TranslateExpression(valueExpression);

					if (RequireSingle(value, statement.line) != ElementType(table.Single()))
						throw TranslationError(statement.line, std::format("{} can't take {}", DescribeType(table.Single()), DescribeType(value.Single())));

					output << indent << dialect.EntryAssigned(table.Place(), key, Plain(value)) << "\n";
					return;
				}

				throw TranslationError(statement.line, "this can't be assigned in generated decryption");
			}

			void TranslateNumericFor(const Statement& statement, std::ostringstream& output, const int depth)
			{
				const auto indent = Indent(depth);

				const auto start = TranslateInteger(*statement.values[0]);
				const auto limit = TranslateInteger(*statement.values[1]);

				int64_t step = 1;

				if (statement.values.size() > 2)
				{
					const auto& stepExpression = *statement.values[2];

					if (stepExpression.kind == ExpressionKind::Integer)
						step = stepExpression.integer;
					else if (stepExpression.kind == ExpressionKind::Unary && stepExpression.text == "-" && stepExpression.operands.front()->kind == ExpressionKind::Integer)
						step = -stepExpression.operands.front()->integer;
					else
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

				if (statement.values.empty())
				{
					currentReturns->push_back({});
					output << indent << dialect.Return({}) << "\n";
					return;
				}

				if (statement.values.size() == 1)
				{
					const auto value = TranslateValues(*statement.values.front());

					if (value.Single() == Type::Nil)
						throw TranslationError(statement.line, "generated decryption can't return nil");

					currentReturns->push_back(value.types);
					output << indent << dialect.Return({ Plain(value) }) << "\n";
					return;
				}

				std::vector<Type> types;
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

			std::string TranslateCondition(const Expression& expression)
			{
				const auto value = TranslateExpression(expression);

				if (!value.presenceCode.empty())
					return value.presenceCode;

				if (value.Single() != Type::Boolean)
					throw TranslationError(expression.line, std::format("{} can't be a condition; in Lua it is always true, so compare it", DescribeType(value.Single())));

				return value.code;
			}

			std::string TranslateInteger(const Expression& expression)
			{
				const auto value = TranslateExpression(expression);

				if (value.types.empty() || value.Single() != Type::Integer)
					throw TranslationError(expression.line, std::format("an integer was expected, not {}", DescribeType(value.Single())));

				return Plain(value);
			}

			Value TranslateTable(const Expression& expression)
			{
				std::string elements;
				auto elementType = Type::Integer;
				bool isConstant = true;

				for (size_t index = 0; index < expression.operands.size(); index++)
				{
					const auto value = TranslateExpression(*expression.operands[index]);

					const auto type = RequireSingle(value, expression.line);

					if (index == 0)
						elementType = type;

					if (type != elementType || (type != Type::Integer && type != Type::Text))
						throw TranslationError(expression.line, "tables only hold integers or strings, not both");

					isConstant = isConstant && value.isConstant;
					elements += (index ? ", " : "") + Plain(value);
				}

				const auto tableType = elementType == Type::Text ? Type::TextTable : Type::Table;

				return { dialect.Table(tableType, elements), { tableType }, {}, isConstant };
			}

			Value TranslateExpression(const Expression& expression)
			{
				auto value = TranslateValues(expression);

				if (value.types.size() > 1)
				{
					value.code = dialect.First(Plain(value));
					value.types.resize(1);
					value.literal.clear();
					value.isConstant = false;
				}

				return value;
			}

			Value TranslateValues(const Expression& expression)
			{
				switch (expression.kind)
				{
				case ExpressionKind::Nil: return { "0", { Type::Nil }, {}, true };
				case ExpressionKind::True: return { "true", { Type::Boolean }, {}, true };
				case ExpressionKind::False: return { "false", { Type::Boolean }, {}, true };
				case ExpressionKind::Integer: return { dialect.Integer(expression.text), { Type::Integer }, {}, true, dialect.HasPlainLiterals() ? expression.text : std::string() };
				case ExpressionKind::Float: throw TranslationError(expression.line, "floating point numbers aren't available in generated decryption");
				case ExpressionKind::String: return { dialect.Text(expression.text), { Type::Text }, {}, false };
				case ExpressionKind::Name: return TranslateName(expression);
				case ExpressionKind::Field:
					if (const auto module = expression.text == "Base" ? ModuleOf(*expression.operands.front()) : std::string(); !module.empty())
						return { module, { Type::Integer }, {}, false };

					throw TranslationError(expression.line, std::format("{} can only be called", BuiltinPath(expression).empty() ? expression.text : BuiltinPath(expression)));
				case ExpressionKind::Index: return TranslateIndex(expression);
				case ExpressionKind::Call: return TranslateCall(expression);
				case ExpressionKind::MethodCall: return TranslateTextCall("string." + expression.text, TranslateArguments(expression, 0), expression.line);
				case ExpressionKind::Unary: return TranslateUnary(expression);
				case ExpressionKind::Binary: return TranslateBinary(expression);
				case ExpressionKind::Function: throw TranslationError(expression.line, "functions can only be defined at the top of the script");
				case ExpressionKind::Table: return TranslateTable(expression);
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

				return { dialect.Value(variable), { symbol->type }, {}, symbol->isConstant, {}, dialect.Place(variable), dialect.Borrowed(variable) };
			}

			Value TranslateIndex(const Expression& expression)
			{
				const auto table = TranslateExpression(*expression.operands.front());

				if (!IsTable(table.Single()))
					throw TranslationError(expression.line, "only tables can be indexed");

				const auto key = TranslateInteger(*expression.operands.back());

				return { dialect.Entry(table.Place(), key), { ElementType(table.Single()) }, dialect.HasEntry(table.Place(), key), false };
			}

			std::vector<Value> TranslateArguments(const Expression& call, const size_t first)
			{
				std::vector<Value> arguments;

				for (size_t index = first; index < call.operands.size(); index++)
				{
					auto value = TranslateExpression(*call.operands[index]);

					RequireSingle(value, call.line);
					value.code = Plain(value);
					arguments.push_back(std::move(value));
				}

				return arguments;
			}

			Value TranslateCall(const Expression& call)
			{
				const auto& callee = *call.operands.front();

				if (const auto builtin = BuiltinOf(callee); !builtin.empty())
					return TranslateBuiltin(builtin, call);

				if (callee.kind != ExpressionKind::Name)
					throw TranslationError(call.line, "only functions of the script and Bits, Process, math, string and table functions can be called");

				const auto* symbol = Find(callee.text);

				if (!symbol)
					throw TranslationError(call.line, std::format("unknown function {}", callee.text));

				if (symbol->kind != Symbol::Kind::Function)
					throw TranslationError(call.line, std::format("{} isn't a function", callee.text));

				if (!symbol->returnsKnown)
					throw TranslationError(call.line, std::format("{} can't call itself in generated decryption", callee.text));

				const auto arguments = TranslateArguments(call, 1);

				if (arguments.size() != symbol->parameterTypes.size())
					throw TranslationError(call.line, std::format("{} takes {} arguments", callee.text, symbol->parameterTypes.size()));

				std::string code = symbol->code + "(";

				for (size_t index = 0; index < arguments.size(); index++)
				{
					if (arguments[index].Single() != symbol->parameterTypes[index])
						throw TranslationError(call.line, std::format("argument {} of {} has to be {}, not {}", index + 1, callee.text, DescribeType(symbol->parameterTypes[index]), DescribeType(arguments[index].Single())));

					code += (index ? ", " : "") + arguments[index].code;
				}

				return { code + ")", symbol->returns, {}, false };
			}

			Value TranslateBuiltin(const std::string& builtin, const Expression& call)
			{
				if (builtin == "Log" || builtin == "print")
					throw TranslationError(call.line, std::format("{} can only be a statement", builtin));

				if (!IsKnownBuiltin(builtin))
					throw TranslationError(call.line, std::format("{} isn't available in generated decryption", builtin));

				const auto arguments = TranslateArguments(call, 1);

				if (builtin.starts_with("string.") || builtin.starts_with("table."))
					return TranslateTextCall(builtin, arguments, call.line);

				const auto expectArguments = [&](const size_t count)
				{
					if (arguments.size() != count)
						throw TranslationError(call.line, std::format("{} takes {} arguments", builtin, count));

					for (const auto& argument : arguments)
					{
						if (argument.Single() != Type::Integer)
							throw TranslationError(call.line, std::format("{} takes integers", builtin));
					}
				};

				const auto width = [&builtin](const std::string_view prefix) { return builtin.substr(prefix.size()); };

				const bool allConstant = std::ranges::all_of(arguments, &Value::isConstant);

				if (builtin.starts_with("Bits.Rol") || builtin.starts_with("Bits.Ror"))
				{
					expectArguments(2);

					const auto function = builtin.starts_with("Bits.Rol") ? "RotateLeft" : "RotateRight";

					return { dialect.SizedHelper(function, width("Bits.Rol"), arguments[0].code + ", " + arguments[1].code), { Type::Integer }, {}, allConstant };
				}

				if (builtin.starts_with("Bits.Bswap"))
				{
					expectArguments(1);

					return { dialect.SizedHelper("ByteSwap", width("Bits.Bswap"), arguments[0].code), { Type::Integer }, {}, allConstant };
				}

				if (builtin == "Bits.Clmul" || builtin == "Bits.ClmulHigh")
				{
					expectArguments(2);

					const auto function = builtin == "Bits.Clmul" ? "CarrylessMultiply" : "CarrylessMultiplyHigh";

					return { dialect.Helper(function, arguments[0].code + ", " + arguments[1].code), { Type::Integer }, {}, allConstant };
				}

				if (builtin == "math.min" || builtin == "math.max")
				{
					expectArguments(2);

					const auto function = builtin == "math.min" ? "MinimumInteger" : "MaximumInteger";

					return { dialect.Helper(function, arguments[0].code + ", " + arguments[1].code), { Type::Integer }, {}, allConstant };
				}

				if (builtin == "Process.Base")
				{
					expectArguments(0);

					return { dialect.ModuleBase(nullptr), { Type::Integer }, {}, false };
				}

				expectArguments(1);

				if (builtin == "Process.ReadPointer" && pointerSize == 4)
					return { dialect.Read("32", false, arguments[0].code), { Type::Integer }, {}, false };

				if (builtin == "Process.ReadPointer" || builtin == "Process.ReadU64")
					return { dialect.Read("64", false, arguments[0].code), { Type::Integer }, {}, false };

				const bool isSigned = builtin.starts_with("Process.ReadI");
				const auto bits = builtin.substr(std::string_view("Process.ReadU").size());

				return { dialect.Read(bits, isSigned, arguments[0].code), { Type::Integer }, {}, false };
			}

			[[nodiscard]] std::string BorrowedCode(const Value& value) const { return value.borrowed.empty() ? dialect.Borrowed(value.code) : value.borrowed; }

			Value TranslateTextCall(const std::string& function, const std::vector<Value>& arguments, const int line) const
			{
				const auto expectArguments = [&](const Type firstType, const Type otherType, const size_t minimum, const size_t maximum)
				{
					if (arguments.size() < minimum || arguments.size() > maximum)
						throw TranslationError(
							line, minimum == maximum ? std::format("{} takes {} arguments in generated decryption", function, minimum) : std::format("{} takes {} to {} arguments in generated decryption", function, minimum, maximum));

					for (size_t index = 0; index < arguments.size(); index++)
					{
						const auto expected = index == 0 ? firstType : otherType;

						if (arguments[index].Single() != expected)
							throw TranslationError(line, std::format("argument {} of {} has to be {}, not {}", index + 1, function, DescribeType(expected), DescribeType(arguments[index].Single())));
					}
				};

				if (function == "string.char")
				{
					std::string characters;

					for (const auto& argument : arguments)
					{
						if (argument.Single() != Type::Integer)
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
					expectArguments(Type::TextTable, Type::Text, 1, 2);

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

					if (IsTable(value.Single()))
						return { dialect.TableLength(value.Place()), { Type::Integer }, {}, false };

					if (value.Single() != Type::Text)
						throw TranslationError(expression.line, std::format("'#' needs a string or a table, not {}", DescribeType(value.Single())));

					return { dialect.TextLength(value.Place()), { Type::Integer }, {}, false };
				}

				const auto operand = TranslateExpression(*expression.operands.front());

				if (operand.Single() != Type::Integer)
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
					const auto whenFalse = TranslateExpression(*expression.operands[1]);

					const bool allBoolean = condition.Single() == Type::Boolean && whenTrue.Single() == Type::Boolean && whenFalse.Single() == Type::Boolean;

					if (!allBoolean)
					{
						if (condition.Single() != Type::Boolean && condition.presenceCode.empty())
							throw TranslationError(expression.line, "the condition of 'a and b or c' has to be a boolean");

						if (whenTrue.Single() != whenFalse.Single())
							throw TranslationError(expression.line, "both results of 'a and b or c' have to be the same kind");

						const auto conditionCode = condition.presenceCode.empty() ? condition.code : condition.presenceCode;

						return { dialect.Chosen(whenTrue.Single(), conditionCode, whenTrue.code, whenFalse.code), whenTrue.types, {}, condition.isConstant && whenTrue.isConstant && whenFalse.isConstant };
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

				if (operation == "==" || operation == "~=")
				{
					const bool equal = operation == "==";

					if (left.Single() == Type::Nil || right.Single() == Type::Nil)
					{
						const auto& other = left.Single() == Type::Nil ? right : left;

						if (other.presenceCode.empty())
							throw TranslationError(expression.line, "only table entries can be compared with nil");

						return { equal ? dialect.Not(other.presenceCode) : other.presenceCode, { Type::Boolean }, {}, false };
					}

					if (left.Single() != right.Single() || IsTable(left.Single()))
						throw TranslationError(expression.line, "only integers, booleans or strings of the same kind can be compared");

					return { dialect.Equal(left.Single(), Operand(left, right), Operand(right, left), equal), { Type::Boolean }, {}, left.isConstant && right.isConstant };
				}

				if (left.Single() != Type::Integer || right.Single() != Type::Integer)
					throw TranslationError(expression.line, std::format("'{}' compares integers", operation));

				return { dialect.Compared(operation, Plain(left), Plain(right)), { Type::Boolean }, {}, left.isConstant && right.isConstant };
			}

			[[nodiscard]] std::string JoinedOperand(const Value& value, const int line) const
			{
				if (value.Single() == Type::Integer)
					return dialect.IntegerText(Plain(value));

				if (value.Single() != Type::Text)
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

				if (left.Single() != Type::Integer || right.Single() != Type::Integer)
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
		return "#include <algorithm>\n#include <bit>\n#include <cstdint>\n#include <initializer_list>\n#include <string>\n#include <tuple>\n#include <unordered_map>\n#include <utility>\n";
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

		try
		{
			return Translator(options).Run(*chunk);
		}
		catch (const std::exception& error)
		{
			return std::unexpected(std::string(error.what()));
		}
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
