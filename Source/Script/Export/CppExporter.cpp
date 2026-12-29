#include "Script/Export/CppExporter.hpp"

#include "Core/Export/Identifier.hpp"
#include "Core/Export/SdkGenerator.hpp"
#include "Core/Export/FeatureFlags.hpp"
#include "Core/Lua/LuaSyntax.hpp"
#include "Script/GameTypes.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <fstream>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace CppExporter
{
	namespace
	{
		using GameTypes::Encoding;
		using LuaSyntax::Block;
		using LuaSyntax::Expression;
		using LuaSyntax::ExpressionKind;
		using LuaSyntax::Statement;
		using LuaSyntax::StatementKind;

		enum class Kind
		{
			Nil,
			Boolean,
			Integer,
			Float,
			String,
			Object,
			Struct,
			Array,
			Void,
		};

		struct Type
		{
			Kind kind = Kind::Nil;
			const Reflection::Struct* structure = nullptr;
			GameTypes::Field arrayField;
		};

		struct Value
		{
			std::string code;
			Type type;
			bool isLiteral = false;
			bool isConcatenation = false;
		};

		using Result = std::expected<Value, std::string>;

		struct Variable
		{
			std::string cppName;
			Type type;
		};

		struct FunctionInfo
		{
			std::string luaName;
			std::string cppName;
			std::vector<std::string> parameterNames;
			std::vector<Type> parameterTypes;
			std::optional<Type> returnType;
			const Statement* statement = nullptr;
			std::string definition;
		};

		const std::unordered_set<std::string> reservedNames{
			"alignas",
			"alignof",
			"asm",
			"auto",
			"bool",
			"case",
			"catch",
			"char",
			"chosenObject",
			"class",
			"const",
			"constexpr",
			"continue",
			"default",
			"delete",
			"double",
			"else",
			"enum",
			"explicit",
			"export",
			"extern",
			"float",
			"friend",
			"goto",
			"inline",
			"int",
			"long",
			"mutable",
			"namespace",
			"new",
			"noexcept",
			"nullptr",
			"operator",
			"private",
			"protected",
			"public",
			"register",
			"return",
			"short",
			"signed",
			"sizeof",
			"static",
			"struct",
			"switch",
			"template",
			"this",
			"throw",
			"try",
			"typedef",
			"typeid",
			"typename",
			"union",
			"unsigned",
			"using",
			"virtual",
			"void",
			"volatile",
			"while",
			"for",
			"if",
			"do",
			"break",
			"output",
			"std",
			"Run",
			"ScriptRuntime",
			"MDKHandler",
			"Memory",
			"Scripts",
			"Offsets",
			"TRUE",
			"FALSE",
		};

		Type MakeType(const Kind kind, const Reflection::Struct* structure = nullptr)
		{
			return Type{ .kind = kind, .structure = structure };
		}

		std::string StringLiteral(const std::string& text)
		{
			std::string literal = "\"";

			for (const char character : text)
			{
				const auto byte = static_cast<unsigned char>(character);

				switch (character)
				{
				case '"': literal += "\\\""; break;
				case '\\': literal += "\\\\"; break;
				case '\n': literal += "\\n"; break;
				case '\t': literal += "\\t"; break;
				case '\r': literal += "\\r"; break;
				default:
					if (byte < 0x20 || byte == 0x7F)
						literal += std::format("\\{:03o}", byte);
					else
						literal += character;
				}
			}

			return literal + "\"s";
		}

		std::string FloatLiteral(const double number)
		{
			auto text = std::format("{}", number);

			if (!text.contains('.') && !text.contains('e') && !text.contains("inf") && !text.contains("nan"))
				text += ".0";

			return text;
		}

		std::string WithoutParentheses(const std::string& code)
		{
			if (code.size() < 2 || code.front() != '(' || code.back() != ')')
				return code;

			int depth = 0;
			bool inString = false;

			for (size_t index = 0; index < code.size(); index++)
			{
				const char character = code[index];

				if (inString)
				{
					if (character == '\\')
						index++;
					else if (character == '"')
						inString = false;

					continue;
				}

				if (character == '"')
					inString = true;
				else if (character == '(')
					depth++;
				else if (character == ')')
				{
					depth--;

					if (depth == 0 && index + 1 < code.size())
						return code;
				}
			}

			return code.substr(1, code.size() - 2);
		}

		bool IsMdkTemplateMember(const Reflection::Member& member)
		{
			return (!member.type.name.empty() && member.type.name.front() == 'F') || member.type.clickable;
		}

		bool IsDefinedInSdk(const Reflection::FieldType& type)
		{
			if (type.clickable && !type.info)
				return false;

			for (const auto& subType : type.subTypes)
			{
				if (!IsDefinedInSdk(subType))
					return false;
			}

			return true;
		}

		bool IsEnumByte(const Reflection::FieldType& type)
		{
			return type.name == "TEnumAsByte" && type.subTypes.size() == 1;
		}

		class Translator
		{
		public:
			Translator(const Reflection::Database& database, const Target target, std::string scriptName) : database(database), target(target), scriptName(std::move(scriptName)) {}

			std::expected<std::string, std::string> Translate(const Block& chunk)
			{
				RegisterFunctions(chunk);

				for (auto& function : functions)
					TranslateFunction(function);

				TranslateRun(chunk);

				if (!errors.empty())
				{
					std::string message;

					for (const auto& error : errors)
						message += error + "\n";

					return std::unexpected(message);
				}

				return Assemble();
			}

		private:
			std::unexpected<std::string> Fail(const int line, const std::string& message) const { return std::unexpected(std::format("line {}: {}", line, message)); }

			void Report(const std::string& error) { errors.push_back(error); }

			void Line(const std::string& text) { body += std::string(static_cast<size_t>(depth), '\t') + text + "\n"; }

			void BlankLine() { body += "\n"; }

			[[nodiscard]] bool IsMdk() const { return target == Target::Mdk; }

			std::string TypeName(const Type& type) const
			{
				switch (type.kind)
				{
				case Kind::Nil: return "nil";
				case Kind::Boolean: return "boolean";
				case Kind::Integer: return "integer";
				case Kind::Float: return "number";
				case Kind::String: return "string";
				case Kind::Object:
				case Kind::Struct: return GameTypes::CppName(*type.structure);
				case Kind::Array: return type.arrayField.type->ToCpp(false);
				case Kind::Void: return "nothing";
				}

				return "unknown";
			}

			std::string CppType(const Type& type) const
			{
				switch (type.kind)
				{
				case Kind::Boolean: return "bool";
				case Kind::Integer: return "int64_t";
				case Kind::Float: return "double";
				case Kind::String: return "std::string";
				case Kind::Object: return GameTypes::CppName(*type.structure) + "*";
				case Kind::Struct: return GameTypes::CppName(*type.structure) + (IsMdk() ? "" : "&");
				case Kind::Void: return "void";
				default: return "auto";
				}
			}

			std::expected<Type, std::string> ParseType(std::string name, const int line) const
			{
				if (name.ends_with('?'))
					name.pop_back();

				if (name == "integer")
					return MakeType(Kind::Integer);

				if (name == "number")
					return MakeType(Kind::Float);

				if (name == "boolean")
					return MakeType(Kind::Boolean);

				if (name == "string")
					return MakeType(Kind::String);

				const auto* structure = GameTypes::FindStruct(database, name);
				if (!structure)
					return Fail(line, std::format("unknown type {}", name));

				return MakeType(structure->isClass ? Kind::Object : Kind::Struct, structure);
			}

			static std::vector<std::string> SplitWords(const std::string& text)
			{
				std::vector<std::string> words;
				std::istringstream stream(text);

				for (std::string word; stream >> word;)
					words.push_back(word);

				return words;
			}

			std::optional<std::string> Annotation(const Statement& statement, const std::string& tag, const std::string& name = {}) const
			{
				for (const auto& annotation : statement.annotations)
				{
					const auto words = SplitWords(annotation);

					if (words.empty() || words.front() != tag)
						continue;

					if (name.empty() && words.size() >= 2)
						return words[1];

					if (!name.empty() && words.size() >= 3 && words[1] == name)
						return words[2];
				}

				return std::nullopt;
			}

			std::string DeclareName(const std::string& luaName)
			{
				std::string base = luaName == "_" ? std::string("index") : Identifier::Sanitize(luaName);

				if (base.empty())
					base = "value";

				if (reservedNames.contains(base) || database.FindType(base))
					base += "Value";

				std::string name = base;

				for (int counter = 2; usedNames.contains(name); counter++)
					name = base + std::to_string(counter);

				usedNames.insert(name);
				return name;
			}

			std::string Declare(const std::string& luaName, const Type& type)
			{
				auto cppName = DeclareName(luaName);
				scopes.back()[luaName] = Variable{ cppName, type };

				return cppName;
			}

			const Variable* FindVariable(const std::string& luaName) const
			{
				for (auto scope = scopes.rbegin(); scope != scopes.rend(); ++scope)
				{
					if (const auto found = scope->find(luaName); found != scope->end())
						return &found->second;
				}

				return nullptr;
			}

			FunctionInfo* FindFunction(const std::string& luaName)
			{
				const auto found = std::ranges::find(functions, luaName, &FunctionInfo::luaName);

				return found != functions.end() ? &*found : nullptr;
			}

			void RegisterFunctions(const Block& chunk)
			{
				std::unordered_set<std::string> functionNames{ "Run" };

				for (const auto& statement : chunk)
				{
					if (statement->kind != StatementKind::Function)
						continue;

					const auto& luaName = statement->names.front();

					if (FindFunction(luaName))
					{
						Report(std::format("line {}: the function {} is defined twice", statement->line, luaName));
						continue;
					}

					FunctionInfo function;
					function.luaName = luaName;
					function.statement = statement.get();
					function.cppName = Identifier::Sanitize(luaName);

					if (reservedNames.contains(function.cppName) || database.FindType(function.cppName))
						function.cppName += "Function";

					for (int counter = 2; functionNames.contains(function.cppName); counter++)
						function.cppName = Identifier::Sanitize(luaName) + std::to_string(counter);

					functionNames.insert(function.cppName);

					for (size_t index = 1; index < statement->names.size(); index++)
					{
						const auto& parameterName = statement->names[index];
						const auto annotation = Annotation(*statement, "@param", parameterName);

						function.parameterNames.push_back(parameterName);

						if (!annotation)
						{
							Report(std::format("line {}: add ---@param {} <type> above {}", statement->line, parameterName, luaName));
							function.parameterTypes.push_back(MakeType(Kind::Nil));
							continue;
						}

						auto type = ParseType(*annotation, statement->line);
						if (!type)
						{
							Report(type.error());
							function.parameterTypes.push_back(MakeType(Kind::Nil));
							continue;
						}

						function.parameterTypes.push_back(*type);
					}

					if (const auto annotation = Annotation(*statement, "@return"))
					{
						auto type = ParseType(*annotation, statement->line);

						if (!type)
							Report(type.error());
						else if (type->kind == Kind::Struct)
							Report(std::format("line {}: functions can't return structs", statement->line));
						else
							function.returnType = *type;
					}

					functions.push_back(std::move(function));
				}
			}

			std::string Signature(const FunctionInfo& function) const
			{
				std::string signature = std::format("inline {} {}([[maybe_unused]] std::ostream& output", CppType(function.returnType.value_or(MakeType(Kind::Void))), function.cppName);

				for (size_t index = 0; index < function.parameterTypes.size(); index++)
					signature += std::format(", {} {}", CppType(function.parameterTypes[index]), parameterCppNames[index]);

				return signature + ")";
			}

			void TranslateFunction(FunctionInfo& function)
			{
				const auto& statement = *function.statement;

				body.clear();
				depth = 2;
				usedNames.clear();
				scopes.assign(1, {});
				parameterCppNames.clear();
				currentFunction = &function;

				for (size_t index = 0; index < function.parameterNames.size(); index++)
					parameterCppNames.push_back(Declare(function.parameterNames[index], function.parameterTypes[index]));

				TranslateBlock(statement.blocks.front());

				if (!function.returnType)
					function.returnType = MakeType(Kind::Void);

				const bool endsWithReturn = !statement.blocks.front().empty() && statement.blocks.front().back()->kind == StatementKind::Return;

				if (function.returnType->kind != Kind::Void && !endsWithReturn)
					Line("return {};");

				function.definition = "\t" + Signature(function) + "\n\t{\n" + body + "\t}\n";

				currentFunction = nullptr;
			}

			void TranslateRun(const Block& chunk)
			{
				body.clear();
				depth = 2;
				usedNames.clear();
				scopes.assign(1, {});
				parameterCppNames.clear();
				currentFunction = nullptr;

				if (IsMdk())
				{
					Line("MDKHandler::NewFrame();");

					if (!chunk.empty())
						BlankLine();
				}

				TranslateBlock(chunk, true);

				runBody = body;
			}

			std::string Assemble() const
			{
				std::string header = "#pragma once\n\n#include \"ScriptRuntime.hpp\"\n\n";

				header += std::format("namespace Scripts::{}\n{{\n\tusing namespace std::string_literals;\n\n", scriptName);

				for (const auto& function : functions)
				{
					std::string declaration = function.definition.substr(1, function.definition.find('\n') - 1);
					header += "\t" + declaration + ";\n\n";
				}

				for (const auto& function : functions)
					header += function.definition + "\n";

				header += "\tinline void Run([[maybe_unused]] std::ostream& output)\n\t{\n" + runBody + "\t}\n}\n";

				return header;
			}

			void TranslateBlock(const Block& block, const bool isChunk = false)
			{
				const Statement* previous = nullptr;

				for (const auto& statement : block)
				{
					if (isChunk && statement->kind == StatementKind::Function)
						continue;

					if (previous && statement->line > previous->lastLine + 1)
						BlankLine();

					previous = statement.get();

					TranslateStatement(*statement);
				}
			}

			void TranslateNestedBlock(const Block& block)
			{
				Line("{");

				depth++;
				scopes.emplace_back();

				TranslateBlock(block);

				scopes.pop_back();
				depth--;

				Line("}");
			}

			void TranslateStatement(const Statement& statement)
			{
				switch (statement.kind)
				{
				case StatementKind::Local: TranslateLocal(statement); return;
				case StatementKind::Assign: TranslateAssign(statement); return;
				case StatementKind::Call: TranslateCallStatement(statement); return;
				case StatementKind::If: TranslateIf(statement); return;
				case StatementKind::While: TranslateWhile(statement); return;
				case StatementKind::NumericFor: TranslateNumericFor(statement); return;
				case StatementKind::GenericFor: TranslateGenericFor(statement); return;
				case StatementKind::Return: TranslateReturn(statement); return;
				case StatementKind::Break: Line("break;"); return;
				case StatementKind::Do: TranslateNestedBlock(statement.blocks.front()); return;
				case StatementKind::Function: Report(std::format("line {}: functions have to be defined at the top level of the script", statement.line)); return;
				}
			}

			bool IsAssignable(const Type& target, const Type& source) const
			{
				switch (target.kind)
				{
				case Kind::Float: return source.kind == Kind::Float || source.kind == Kind::Integer;
				case Kind::Object: return source.kind == Kind::Nil || (source.kind == Kind::Object && GameTypes::Inherits(*source.structure, *target.structure));
				case Kind::Struct: return source.kind == Kind::Struct && source.structure == target.structure;
				case Kind::Array: return false;
				default: return source.kind == target.kind;
				}
			}

			std::expected<std::string, std::string> ConvertTo(const Value& value, const Type& type, const int line, const std::string& context) const
			{
				if (!IsAssignable(type, value.type))
					return Fail(line, std::format("{} needs {}, not {}", context, TypeName(type), TypeName(value.type)));

				if (value.type.kind == Kind::Nil)
					return std::string("nullptr");

				if (type.kind == Kind::Float && value.type.kind == Kind::Integer)
					return value.isLiteral ? value.code + ".0" : std::format("static_cast<double>({})", WithoutParentheses(value.code));

				return WithoutParentheses(value.code);
			}

			std::string Declaration(const Type& type, const std::string& cppName) const
			{
				if (type.kind == Kind::Struct || type.kind == Kind::Array)
					return (IsMdk() ? "auto " : "auto& ") + cppName;

				return CppType(type) + " " + cppName;
			}

			void TranslateLocal(const Statement& statement)
			{
				if (statement.values.size() > statement.names.size())
				{
					Report(std::format("line {}: more values than variables", statement.line));
					return;
				}

				for (size_t index = 0; index < statement.names.size(); index++)
				{
					const auto& luaName = statement.names[index];

					std::optional<Type> declaredType;

					if (const auto annotation = Annotation(statement, "@type"); annotation && index == 0)
					{
						auto type = ParseType(*annotation, statement.line);
						if (!type)
						{
							Report(type.error());
							return;
						}

						declaredType = *type;
					}

					Value value{ "nullptr", MakeType(Kind::Nil) };

					if (index < statement.values.size())
					{
						auto translated = TranslateExpression(*statement.values[index]);
						if (!translated)
						{
							Report(translated.error());
							return;
						}

						value = std::move(*translated);
					}

					if (value.type.kind == Kind::Void)
					{
						Report(std::format("line {}: {} gets a call that returns nothing", statement.line, luaName));
						return;
					}

					const Type type = declaredType.value_or(value.type);

					if (type.kind == Kind::Nil)
					{
						Report(std::format("line {}: {} starts as nil, add ---@type <type> above it", statement.line, luaName));
						return;
					}

					if (index >= statement.values.size() && (type.kind == Kind::Struct || type.kind == Kind::Array))
					{
						Report(std::format("line {}: {} needs a value", statement.line, luaName));
						return;
					}

					std::string initializer;

					if (index >= statement.values.size() || value.type.kind == Kind::Nil)
					{
						const std::string defaults[] = { "nullptr", "false", "0", "0.0", "std::string()" };

						initializer = type.kind == Kind::Object ? defaults[0] : type.kind == Kind::Boolean ? defaults[1] : type.kind == Kind::Integer ? defaults[2] : type.kind == Kind::Float ? defaults[3] : defaults[4];
					}
					else if (!declaredType)
						initializer = WithoutParentheses(value.code);
					else
					{
						auto converted = ConvertTo(value, type, statement.line, luaName);
						if (!converted)
						{
							Report(converted.error());
							return;
						}

						initializer = *converted;
					}

					const auto cppName = Declare(luaName, type);

					Line(std::format("{} = {};", Declaration(type, cppName), initializer));
				}
			}

			void TranslateAssign(const Statement& statement)
			{
				if (statement.targets.size() != 1 || statement.values.size() != 1)
				{
					Report(std::format("line {}: assign one value per statement", statement.line));
					return;
				}

				const auto& targetExpression = *statement.targets.front();

				auto value = TranslateExpression(*statement.values.front());
				if (!value)
				{
					Report(value.error());
					return;
				}

				if (targetExpression.kind == ExpressionKind::Name)
				{
					const auto* variable = FindVariable(targetExpression.text);
					if (!variable)
					{
						Report(std::format("line {}: {} isn't a local variable; declare it with local", statement.line, targetExpression.text));
						return;
					}

					if (variable->type.kind == Kind::Struct || variable->type.kind == Kind::Array)
					{
						Report(std::format("line {}: {} holds a {} and can't be reassigned", statement.line, targetExpression.text, TypeName(variable->type)));
						return;
					}

					auto converted = ConvertTo(*value, variable->type, statement.line, targetExpression.text);
					if (!converted)
					{
						Report(converted.error());
						return;
					}

					Line(std::format("{} = {};", variable->cppName, *converted));
					return;
				}

				if (targetExpression.kind == ExpressionKind::Index)
				{
					Report(std::format("line {}: array elements can't be assigned", statement.line));
					return;
				}

				auto object = TranslateExpression(*targetExpression.operands.front());
				if (!object)
				{
					Report(object.error());
					return;
				}

				if (object->type.kind != Kind::Object && object->type.kind != Kind::Struct)
				{
					Report(std::format("line {}: {} has no fields", statement.line, TypeName(object->type)));
					return;
				}

				if (auto written = WriteMember(*object, targetExpression.text, *value, statement.line); !written)
					Report(written.error());
			}

			std::expected<void, std::string> WriteMember(const Value& object, const std::string& memberName, const Value& value, const int line)
			{
				auto member = GameTypes::FindMember(database, *object.type.structure, memberName);
				if (!member)
					return Fail(line, member.error());

				const auto& field = member->field;
				const auto description = GameTypes::CppName(*member->owner) + "." + memberName;

				Type fieldType;

				switch (field.encoding)
				{
				case Encoding::Boolean:
				case Encoding::Bit: fieldType = MakeType(Kind::Boolean); break;
				case Encoding::Signed:
				case Encoding::Unsigned:
				case Encoding::Enum: fieldType = MakeType(Kind::Integer); break;
				case Encoding::Float:
				case Encoding::Double: fieldType = MakeType(Kind::Float); break;
				case Encoding::Object: fieldType = MakeType(Kind::Object, field.structure); break;
				default: return Fail(line, description + " can't be assigned in scripts");
				}

				if (!IsAssignable(fieldType, value.type))
					return Fail(line, std::format("{} needs {}, not {}", description, TypeName(fieldType), TypeName(value.type)));

				const auto& memberType = member->member->type;
				const auto storedType = field.encoding == Encoding::Object ? GameTypes::CppName(*field.structure) + "*" : memberType.ToCpp(false);

				std::string converted;

				if (field.encoding == Encoding::Enum && IsEnumByte(memberType))
					converted = std::format("{}(static_cast<{}>({}))", storedType, memberType.subTypes.front().ToCpp(false), WithoutParentheses(value.code));
				else if (field.encoding == Encoding::Object && value.type.kind == Kind::Nil)
					converted = IsMdk() ? std::format("static_cast<{}>(nullptr)", storedType) : "nullptr";
				else if (field.encoding == Encoding::Object && !IsMdk())
					converted = WithoutParentheses(value.code);
				else
					converted = std::format("static_cast<{}>({})", storedType, WithoutParentheses(value.code));

				if (!IsMdk())
				{
					if (!IsDefinedInSdk(memberType))
						return Fail(line, description + " isn't defined in the internal SDK");

					Line(std::format("{}{}{} = {};", object.code, object.type.kind == Kind::Object ? "->" : ".", member->name, converted));
					return {};
				}

				const auto ownerName = GameTypes::CppName(*member->owner);
				const auto instance = object.type.kind == Kind::Struct ? std::format("static_cast<const {}&>({})", ownerName, object.code) : MdkInstance(object, *member->owner);
				const auto memberPointer = IsMdkTemplateMember(*member->member) ? std::format("&{}::{}<{}>", ownerName, member->name, memberType.ToCpp(false)) : std::format("&{}::{}", ownerName, member->name);

				Line(std::format("MDKHandler::Write({}, {}, {});", instance, memberPointer, converted));
				return {};
			}

			void TranslateCallStatement(const Statement& statement)
			{
				const auto& call = *statement.values.front();

				if (call.kind == ExpressionKind::Call && call.operands.front()->kind == ExpressionKind::Name && !FindVariable(call.operands.front()->text))
				{
					const auto& name = call.operands.front()->text;

					if (name == "print" || name == "Log")
					{
						TranslatePrint(call);
						return;
					}
				}

				auto value = TranslateExpression(call);
				if (!value)
				{
					Report(value.error());
					return;
				}

				Line(WithoutParentheses(value->code) + ";");
			}

			void TranslatePrint(const Expression& call)
			{
				std::string line = "output";

				for (size_t index = 1; index < call.operands.size(); index++)
				{
					auto argument = TranslateExpression(*call.operands[index]);
					if (!argument)
					{
						Report(argument.error());
						return;
					}

					auto text = TextOf(*argument, call.line);
					if (!text)
					{
						Report(text.error());
						return;
					}

					if (index > 1)
						line += " << '\\t'";

					line += " << " + *text;
				}

				Line(line + " << '\\n';");
			}

			std::expected<std::string, std::string> Condition(const Value& value, const int line) const
			{
				switch (value.type.kind)
				{
				case Kind::Boolean: return WithoutParentheses(value.code);
				case Kind::Object: return std::format("{} != nullptr", value.code);
				case Kind::Nil: return std::string("false");
				default: return Fail(line, std::format("{} values can't be conditions; in Lua they are always true, so compare them", TypeName(value.type)));
				}
			}

			std::expected<std::string, std::string> TranslateCondition(const Expression& expression)
			{
				if (IsLogic(expression))
				{
					const auto left = TranslateCondition(*expression.operands[0]);
					if (!left)
						return left;

					const auto right = TranslateCondition(*expression.operands[1]);
					if (!right)
						return right;

					const auto operandCode = [&](const Expression& operand, const std::string& condition) { return IsLogic(operand) && operand.text != expression.text ? std::format("({})", condition) : condition; };

					return std::format("{} {} {}", operandCode(*expression.operands[0], *left), expression.text == "and" ? "&&" : "||", operandCode(*expression.operands[1], *right));
				}

				auto value = TranslateExpression(expression);
				if (!value)
					return std::unexpected(value.error());

				return Condition(*value, expression.line);
			}

			void TranslateIf(const Statement& statement)
			{
				for (size_t index = 0; index < statement.blocks.size(); index++)
				{
					if (index < statement.values.size())
					{
						auto condition = TranslateCondition(*statement.values[index]);
						if (!condition)
						{
							Report(condition.error());
							return;
						}

						Line(std::format("{}if ({})", index == 0 ? "" : "else ", *condition));
					}
					else
						Line("else");

					TranslateNestedBlock(statement.blocks[index]);
				}
			}

			void TranslateWhile(const Statement& statement)
			{
				auto condition = TranslateCondition(*statement.values.front());
				if (!condition)
				{
					Report(condition.error());
					return;
				}

				Line(std::format("while ({})", *condition));

				TranslateNestedBlock(statement.blocks.front());
			}

			static std::optional<double> LiteralNumber(const Expression& expression)
			{
				if (expression.kind == ExpressionKind::Integer)
					return static_cast<double>(expression.integer);

				if (expression.kind == ExpressionKind::Float)
					return expression.number;

				if (expression.kind == ExpressionKind::Unary && expression.text == "-")
				{
					if (const auto inner = LiteralNumber(*expression.operands.front()))
						return -*inner;
				}

				return std::nullopt;
			}

			void TranslateNumericFor(const Statement& statement)
			{
				std::vector<Value> parts;

				for (const auto& expression : statement.values)
				{
					auto value = TranslateExpression(*expression);
					if (!value)
					{
						Report(value.error());
						return;
					}

					if (value->type.kind != Kind::Integer && value->type.kind != Kind::Float)
					{
						Report(std::format("line {}: for loop limits have to be numbers, not {}", statement.line, TypeName(value->type)));
						return;
					}

					parts.push_back(std::move(*value));
				}

				const bool isFloat = std::ranges::any_of(parts, [](const Value& part) { return part.type.kind == Kind::Float; });

				const auto loopType = MakeType(isFloat ? Kind::Float : Kind::Integer);

				double step = 1.0;

				if (statement.values.size() == 3)
				{
					const auto literalStep = LiteralNumber(*statement.values[2]);
					if (!literalStep || *literalStep == 0.0)
					{
						Report(std::format("line {}: the for loop step has to be a number literal other than 0", statement.line));
						return;
					}

					step = *literalStep;
				}

				scopes.emplace_back();

				const auto variable = Declare(statement.names.front(), loopType);
				const auto limit = DeclareName(statement.names.front() + "Limit");

				const auto start = *ConvertTo(parts[0], loopType, statement.line, "the loop start");
				const auto stop = *ConvertTo(parts[1], loopType, statement.line, "the loop limit");

				const auto comparison = step > 0 ? "<=" : ">=";

				std::string increment;

				if (step == 1.0)
					increment = "++" + variable;
				else if (step == -1.0)
					increment = "--" + variable;
				else
					increment = std::format("{} += {}", variable, WithoutParentheses(parts[2].code));

				Line(std::format("for ({} {} = {}, {} = {}; {} {} {}; {})", CppType(loopType), variable, start, limit, stop, variable, comparison, limit, increment));

				TranslateNestedBlock(statement.blocks.front());

				scopes.pop_back();
			}

			void TranslateGenericFor(const Statement& statement)
			{
				const auto* iterator = statement.values.size() == 1 ? statement.values.front().get() : nullptr;

				const bool isIpairs =
					iterator && iterator->kind == ExpressionKind::Call && iterator->operands.size() == 2 && iterator->operands.front()->kind == ExpressionKind::Name && iterator->operands.front()->text == "ipairs" && !FindVariable("ipairs");

				if (!isIpairs || statement.names.size() > 2)
				{
					Report(std::format("line {}: only 'for index, element in ipairs(array)' loops are supported", statement.line));
					return;
				}

				auto array = TranslateExpression(*iterator->operands[1]);
				if (!array)
				{
					Report(array.error());
					return;
				}

				if (array->type.kind != Kind::Array)
				{
					Report(std::format("line {}: ipairs needs an array, not {}", statement.line, TypeName(array->type)));
					return;
				}

				auto element = GameTypes::ArrayElement(database, array->type.arrayField);
				if (!element)
				{
					Report(std::format("line {}: {}", statement.line, element.error()));
					return;
				}

				std::string arrayName = array->code;

				if (iterator->operands[1]->kind != ExpressionKind::Name)
				{
					arrayName = DeclareName(statement.names.back() + "Array");
					Line(std::format("{} = {};", Declaration(array->type, arrayName), array->code));
				}

				scopes.emplace_back();

				const auto indexName = Declare(statement.names.front(), MakeType(Kind::Integer));

				Line(std::format("for (int64_t {} = 1; {} <= {}.Num(); ++{})", indexName, indexName, arrayName, indexName));
				Line("{");

				depth++;
				scopes.emplace_back();

				if (statement.names.size() == 2)
				{
					auto elementValue = ReadElement(Value{ arrayName, array->type }, Value{ indexName, MakeType(Kind::Integer) }, *element, statement.line);
					if (!elementValue)
						Report(elementValue.error());
					else
					{
						const auto elementName = Declare(statement.names[1], elementValue->type);

						Line(std::format("{} = {};", Declaration(elementValue->type, elementName), WithoutParentheses(elementValue->code)));

						if (!statement.blocks.front().empty())
							BlankLine();
					}
				}

				TranslateBlock(statement.blocks.front());

				scopes.pop_back();
				depth--;

				Line("}");

				scopes.pop_back();
			}

			void TranslateReturn(const Statement& statement)
			{
				if (!currentFunction)
				{
					if (!statement.values.empty())
						Report(std::format("line {}: the script itself can't return a value", statement.line));
					else
						Line("return;");

					return;
				}

				if (statement.values.size() > 1)
				{
					Report(std::format("line {}: functions can only return one value", statement.line));
					return;
				}

				if (statement.values.empty())
				{
					if (currentFunction->returnType && currentFunction->returnType->kind != Kind::Void)
					{
						Report(std::format("line {}: {} has to return {}", statement.line, currentFunction->luaName, TypeName(*currentFunction->returnType)));
						return;
					}

					currentFunction->returnType = MakeType(Kind::Void);
					Line("return;");
					return;
				}

				auto value = TranslateExpression(*statement.values.front());
				if (!value)
				{
					Report(value.error());
					return;
				}

				if (!currentFunction->returnType)
				{
					if (value->type.kind == Kind::Nil || value->type.kind == Kind::Struct || value->type.kind == Kind::Array || value->type.kind == Kind::Void)
					{
						Report(std::format("line {}: add ---@return <type> above {}", statement.line, currentFunction->luaName));
						return;
					}

					currentFunction->returnType = value->type;
				}

				auto converted = ConvertTo(*value, *currentFunction->returnType, statement.line, currentFunction->luaName + " return value");
				if (!converted)
				{
					Report(converted.error());
					return;
				}

				Line(std::format("return {};", *converted));
			}

			std::string MdkInstance(const Value& object, const Reflection::Struct& owner) const
			{
				if (object.type.kind == Kind::Struct)
					return object.code;

				const auto ownerName = GameTypes::CppName(owner);

				if (owner.supers.empty())
					return std::format("MDKHandler::Get<{}>({})", ownerName, WithoutParentheses(object.code));

				return std::format("MDKHandler::Get<{}, {}>({})", ownerName, GameTypes::CppName(*owner.supers.front()), WithoutParentheses(object.code));
			}

			Result Convert(const std::string& storage, const GameTypes::Field& field, const Reflection::FieldType& type, const int line) const
			{
				switch (field.encoding)
				{
				case Encoding::Boolean:
				case Encoding::Bit: return Value{ std::format("static_cast<bool>({})", storage), MakeType(Kind::Boolean) };

				case Encoding::Signed:
				case Encoding::Unsigned: return Value{ std::format("static_cast<int64_t>({})", storage), MakeType(Kind::Integer) };

				case Encoding::Enum:
					if (IsEnumByte(type))
						return Value{ std::format("static_cast<int64_t>(static_cast<{}>({}))", type.subTypes.front().ToCpp(false), storage), MakeType(Kind::Integer) };

					return Value{ std::format("static_cast<int64_t>({})", storage), MakeType(Kind::Integer) };

				case Encoding::Float:
				case Encoding::Double: return Value{ std::format("static_cast<double>({})", storage), MakeType(Kind::Float) };

				case Encoding::Object: return Value{ storage, MakeType(Kind::Object, field.structure) };

				case Encoding::String:
					if (IsMdk())
						return Value{ storage + ".ToString()", MakeType(Kind::String) };

					return Value{ std::format("ScriptRuntime::Text({})", storage), MakeType(Kind::String) };

				case Encoding::Name:
					if (IsMdk())
						return Value{ std::format("ScriptRuntime::NameText({})", storage), MakeType(Kind::String) };

					return Value{ storage + ".ToString()", MakeType(Kind::String) };

				case Encoding::Struct: return Value{ storage, MakeType(Kind::Struct, field.structure) };

				case Encoding::Array:
				{
					Type arrayType = MakeType(Kind::Array);
					arrayType.arrayField = field;

					return Value{ storage, arrayType };
				}
				}

				return Fail(line, "unsupported value");
			}

			Result ReadMember(const Value& object, const std::string& memberName, const int line) const
			{
				auto member = GameTypes::FindMember(database, *object.type.structure, memberName);
				if (!member)
					return Fail(line, member.error());

				const auto& memberType = member->member->type;

				std::string storage;

				if (IsMdk())
				{
					const auto accessor = IsMdkTemplateMember(*member->member) ? std::format("{}<{}>()", member->name, memberType.ToCpp(false)) : member->name + "()";

					storage = MdkInstance(object, *member->owner) + "." + accessor;
				}
				else
				{
					if (!IsDefinedInSdk(memberType))
						return Fail(line, std::format("{}.{} isn't defined in the internal SDK", GameTypes::CppName(*member->owner), memberName));

					storage = object.code + (object.type.kind == Kind::Object ? "->" : ".") + member->name;
				}

				return Convert(storage, member->field, memberType, line);
			}

			Result ReadElement(const Value& array, const Value& index, const GameTypes::Field& element, const int line) const
			{
				std::string position = std::format("static_cast<int32_t>({} - 1)", WithoutParentheses(index.code));

				int64_t literalIndex = 0;

				if (index.isLiteral && std::from_chars(index.code.data(), index.code.data() + index.code.size(), literalIndex).ec == std::errc())
					position = std::to_string(literalIndex - 1);

				const auto storage = IsMdk() ? std::format("{}.Get({})", array.code, position) : std::format("{}[{}]", array.code, position);

				return Convert(storage, element, array.type.arrayField.type->subTypes.front(), line);
			}

			std::string IntegerArgument(const Value& value) const { return value.isLiteral ? std::format("int64_t{{{}}}", value.code) : WithoutParentheses(value.code); }

			std::expected<std::string, std::string> TextOf(const Value& value, const int line) const
			{
				switch (value.type.kind)
				{
				case Kind::String: return value.code;
				case Kind::Integer: return std::format("ScriptRuntime::Text({})", IntegerArgument(value));
				case Kind::Float:
				case Kind::Boolean: return std::format("ScriptRuntime::Text({})", WithoutParentheses(value.code));
				case Kind::Nil: return std::string("\"nil\"s");
				case Kind::Object: return std::format("ScriptRuntime::ObjectText(\"{}\", {})", GameTypes::CppName(*value.type.structure), WithoutParentheses(value.code));

				case Kind::Struct:
					if (IsMdk())
						return std::format("ScriptRuntime::AddressText(\"{}\", {}.Address())", GameTypes::CppName(*value.type.structure), value.code);

					return std::format("ScriptRuntime::AddressText(\"{}\", reinterpret_cast<uintptr_t>(&{}))", GameTypes::CppName(*value.type.structure), value.code);

				default: return Fail(line, std::format("{} values can't be turned into text", TypeName(value.type)));
				}
			}

			Result TranslateExpression(const Expression& expression)
			{
				switch (expression.kind)
				{
				case ExpressionKind::Nil: return Value{ "nullptr", MakeType(Kind::Nil), true };
				case ExpressionKind::True: return Value{ "true", MakeType(Kind::Boolean), true };
				case ExpressionKind::False: return Value{ "false", MakeType(Kind::Boolean), true };
				case ExpressionKind::Integer: return Value{ std::to_string(expression.integer), MakeType(Kind::Integer), true };
				case ExpressionKind::Float: return Value{ FloatLiteral(expression.number), MakeType(Kind::Float), true };
				case ExpressionKind::String: return Value{ StringLiteral(expression.text), MakeType(Kind::String), true };
				case ExpressionKind::Name: return TranslateName(expression);
				case ExpressionKind::Field: return TranslateField(expression);
				case ExpressionKind::Index: return TranslateIndex(expression);
				case ExpressionKind::Call: return TranslateCall(expression);
				case ExpressionKind::MethodCall: return TranslateMethodCall(expression);
				case ExpressionKind::Unary: return TranslateUnary(expression);
				case ExpressionKind::Binary: return TranslateBinary(expression);
				case ExpressionKind::Function: return Fail(expression.line, "anonymous functions aren't supported in exported scripts");
				case ExpressionKind::Table: return Fail(expression.line, "tables aren't supported in exported scripts");
				}

				return Fail(expression.line, "unsupported expression");
			}

			Result TranslateName(const Expression& expression) const
			{
				if (const auto* variable = FindVariable(expression.text))
					return Value{ variable->cppName, variable->type };

				if (GameTypes::FindEnum(database, expression.text))
					return Fail(expression.line, std::format("use a value of {}, like {}.Name", expression.text, expression.text));

				return Fail(expression.line, std::format("unknown variable {}; scripts only use local variables", expression.text));
			}

			Result TranslateField(const Expression& expression)
			{
				const auto& objectExpression = *expression.operands.front();

				if (objectExpression.kind == ExpressionKind::Name && !FindVariable(objectExpression.text))
				{
					if (const auto* enumeration = GameTypes::FindEnum(database, objectExpression.text))
					{
						const auto value = GameTypes::EnumValue(*enumeration, expression.text);
						if (!value)
							return Fail(expression.line, std::format("{} has no value {}", objectExpression.text, expression.text));

						return Value{ std::to_string(*value), MakeType(Kind::Integer), true };
					}

					if (objectExpression.text == "math" && expression.text == "pi")
						return Value{ "3.141592653589793", MakeType(Kind::Float), true };

					if (objectExpression.text == "math" && expression.text == "huge")
						return Value{ "std::numeric_limits<double>::infinity()", MakeType(Kind::Float) };
				}

				auto object = TranslateExpression(objectExpression);
				if (!object)
					return object;

				if (object->type.kind != Kind::Object && object->type.kind != Kind::Struct)
					return Fail(expression.line, std::format("{} has no field {}", TypeName(object->type), expression.text));

				return ReadMember(*object, expression.text, expression.line);
			}

			Result TranslateIndex(const Expression& expression)
			{
				auto array = TranslateExpression(*expression.operands[0]);
				if (!array)
					return array;

				if (array->type.kind != Kind::Array)
					return Fail(expression.line, std::format("only arrays can be indexed, not {}", TypeName(array->type)));

				auto index = TranslateExpression(*expression.operands[1]);
				if (!index)
					return index;

				if (index->type.kind != Kind::Integer)
					return Fail(expression.line, std::format("array indexes have to be integers, not {}", TypeName(index->type)));

				auto element = GameTypes::ArrayElement(database, array->type.arrayField);
				if (!element)
					return Fail(expression.line, element.error());

				return ReadElement(*array, *index, *element, expression.line);
			}

			std::expected<std::vector<Value>, std::string> TranslateArguments(const Expression& call, const size_t first)
			{
				std::vector<Value> arguments;

				for (size_t index = first; index < call.operands.size(); index++)
				{
					auto argument = TranslateExpression(*call.operands[index]);
					if (!argument)
						return std::unexpected(argument.error());

					arguments.push_back(std::move(*argument));
				}

				return arguments;
			}

			std::expected<const Reflection::Struct*, std::string> ClassArgument(const Expression& call, const size_t index) const
			{
				if (index >= call.operands.size() || call.operands[index]->kind != ExpressionKind::String)
					return Fail(call.line, "the class name has to be a string literal");

				const auto& className = call.operands[index]->text;
				const auto* structure = GameTypes::FindStruct(database, className);

				if (!structure || !structure->isClass)
					return Fail(call.line, className + " isn't a class in the dump");

				return structure;
			}

			Result TranslateCall(const Expression& call)
			{
				const auto& callee = *call.operands.front();

				if (callee.kind == ExpressionKind::Field && callee.operands.front()->kind == ExpressionKind::Name && !FindVariable(callee.operands.front()->text))
				{
					const auto& library = callee.operands.front()->text;

					if (library == "math")
						return TranslateMath(call, callee.text);

					if (library == "Process")
						return Fail(call.line, "Process functions only work inside UEDumper");
				}

				if (callee.kind != ExpressionKind::Name || FindVariable(callee.text))
					return Fail(call.line, "only functions can be called");

				const auto& name = callee.text;
				const size_t argumentCount = call.operands.size() - 1;

				auto arguments = TranslateArguments(call, 1);
				if (!arguments)
					return std::unexpected(arguments.error());

				if (name == "print" || name == "Log")
					return Fail(call.line, name + " can only be used as a statement");

				if (name == "tostring" && argumentCount == 1)
				{
					auto text = TextOf(arguments->front(), call.line);
					if (!text)
						return std::unexpected(text.error());

					return Value{ *text, MakeType(Kind::String) };
				}

				if (name == "Hex" && (argumentCount == 1 || argumentCount == 2))
				{
					for (const auto& argument : *arguments)
					{
						if (argument.type.kind != Kind::Integer)
							return Fail(call.line, "Hex needs integers");
					}

					const auto width = argumentCount == 2 ? ", " + IntegerArgument(arguments->at(1)) : std::string();

					return Value{ std::format("ScriptRuntime::Hex({}{})", IntegerArgument(arguments->front()), width), MakeType(Kind::String) };
				}

				if (name == "GetWorld" && argumentCount == 0)
				{
					const auto* world = GameTypes::FindStruct(database, "UWorld");
					if (!world)
						return Fail(call.line, "UWorld isn't in the dump");

					return Value{ "ScriptRuntime::GetWorld()", MakeType(Kind::Object, world) };
				}

				if (name == "FindObject" && (argumentCount == 1 || argumentCount == 2))
				{
					if (arguments->front().type.kind != Kind::String)
						return Fail(call.line, "FindObject needs a path string");

					const Reflection::Struct* structure = GameTypes::FindStruct(database, "UObject");

					if (argumentCount == 2)
					{
						auto classArgument = ClassArgument(call, 2);
						if (!classArgument)
							return std::unexpected(classArgument.error());

						structure = *classArgument;
					}

					if (IsMdk())
						return Value{ std::format("ScriptRuntime::FindObject<{}>({}, \"{}\")", GameTypes::CppName(*structure), WithoutParentheses(arguments->front().code), GameTypes::ClassName(*structure)),
							MakeType(Kind::Object, structure) };

					return Value{ std::format("ScriptRuntime::FindObject<{}>({})", GameTypes::CppName(*structure), WithoutParentheses(arguments->front().code)), MakeType(Kind::Object, structure) };
				}

				auto* function = FindFunction(name);
				if (!function)
					return Fail(call.line, std::format("unknown function {}", name));

				if (argumentCount != function->parameterTypes.size())
					return Fail(call.line, std::format("{} takes {} arguments, not {}", name, function->parameterTypes.size(), argumentCount));

				if (!function->returnType)
					return Fail(call.line, std::format("the return type of {} isn't known here; add ---@return <type> above it", name));

				std::string code = function->cppName + "(output";

				for (size_t index = 0; index < argumentCount; index++)
				{
					auto converted = ConvertTo(arguments->at(index), function->parameterTypes[index], call.line, std::format("argument {} of {}", index + 1, name));
					if (!converted)
						return std::unexpected(converted.error());

					code += ", " + *converted;
				}

				return Value{ code + ")", *function->returnType };
			}

			Result TranslateMath(const Expression& call, const std::string& name)
			{
				auto arguments = TranslateArguments(call, 1);
				if (!arguments)
					return std::unexpected(arguments.error());

				for (const auto& argument : *arguments)
				{
					if (argument.type.kind != Kind::Integer && argument.type.kind != Kind::Float)
						return Fail(call.line, std::format("math.{} needs numbers", name));
				}

				const auto asDouble = [this](const Value& value) { return *ConvertTo(value, MakeType(Kind::Float), 0, std::string()); };

				const size_t count = arguments->size();

				if ((name == "floor" || name == "ceil") && count == 1)
				{
					if (arguments->front().type.kind == Kind::Integer)
						return arguments->front();

					return Value{ std::format("static_cast<int64_t>(std::{}({}))", name, asDouble(arguments->front())), MakeType(Kind::Integer) };
				}

				if (name == "abs" && count == 1)
				{
					if (arguments->front().type.kind == Kind::Integer)
						return Value{ std::format("std::abs({})", IntegerArgument(arguments->front())), MakeType(Kind::Integer) };

					return Value{ std::format("std::abs({})", asDouble(arguments->front())), MakeType(Kind::Float) };
				}

				if ((name == "sqrt" || name == "sin" || name == "cos" || name == "tan" || name == "exp") && count == 1)
					return Value{ std::format("std::{}({})", name, asDouble(arguments->front())), MakeType(Kind::Float) };

				if (name == "atan" && (count == 1 || count == 2))
				{
					if (count == 1)
						return Value{ std::format("std::atan({})", asDouble(arguments->front())), MakeType(Kind::Float) };

					return Value{ std::format("std::atan2({}, {})", asDouble(arguments->at(0)), asDouble(arguments->at(1))), MakeType(Kind::Float) };
				}

				if ((name == "min" || name == "max") && count == 2)
				{
					if (arguments->at(0).type.kind == Kind::Integer && arguments->at(1).type.kind == Kind::Integer)
						return Value{ std::format("std::{}<int64_t>({}, {})", name, WithoutParentheses(arguments->at(0).code), WithoutParentheses(arguments->at(1).code)), MakeType(Kind::Integer) };

					if (arguments->at(0).type.kind != arguments->at(1).type.kind)
						return Fail(call.line, std::format("math.{} needs two integers or two floats; Lua keeps the type of the value it picks", name));

					return Value{ std::format("std::{}<double>({}, {})", name, WithoutParentheses(arguments->at(0).code), WithoutParentheses(arguments->at(1).code)), MakeType(Kind::Float) };
				}

				return Fail(call.line, std::format("math.{} with {} arguments isn't supported", name, count));
			}

			Result TranslateMethodCall(const Expression& call)
			{
				auto object = TranslateExpression(*call.operands.front());
				if (!object)
					return object;

				const auto& method = call.text;
				const size_t argumentCount = call.operands.size() - 1;

				if (object->type.kind == Kind::Struct && method == "Address" && argumentCount == 0)
				{
					if (IsMdk())
						return Value{ std::format("static_cast<int64_t>({}.Address())", object->code), MakeType(Kind::Integer) };

					return Value{ std::format("static_cast<int64_t>(reinterpret_cast<uintptr_t>(&{}))", object->code), MakeType(Kind::Integer) };
				}

				if (object->type.kind != Kind::Object)
					return Fail(call.line, std::format("{} has no method {}", TypeName(object->type), method));

				const auto pointer = WithoutParentheses(object->code);

				if (method == "Address" && argumentCount == 0)
					return Value{ std::format("static_cast<int64_t>(reinterpret_cast<uintptr_t>({}))", pointer), MakeType(Kind::Integer) };

				if (method == "As" && argumentCount == 1)
				{
					auto structure = ClassArgument(call, 1);
					if (!structure)
						return std::unexpected(structure.error());

					return Value{ std::format("reinterpret_cast<{}*>({})", GameTypes::CppName(**structure), pointer), MakeType(Kind::Object, *structure) };
				}

				if ((method == "GetName" || method == "GetPathName") && argumentCount == 0)
				{
					if (IsMdk())
						return Value{ std::format("ScriptRuntime::{}({})", method == "GetName" ? "Name" : "PathName", pointer), MakeType(Kind::String) };

					return Value{ std::format("{}->{}()", object->code, method), MakeType(Kind::String) };
				}

				if (method == "IsA" && argumentCount == 1)
				{
					auto structure = ClassArgument(call, 1);
					if (!structure)
						return std::unexpected(structure.error());

					if (IsMdk())
						return Value{ std::format("ScriptRuntime::IsA({}, \"{}\")", pointer, GameTypes::ClassName(**structure)), MakeType(Kind::Boolean) };

					return Value{ std::format("{}->IsA({}::StaticClass())", object->code, GameTypes::CppName(**structure)), MakeType(Kind::Boolean) };
				}

				if (method == "Cast" && argumentCount == 1)
				{
					auto structure = ClassArgument(call, 1);
					if (!structure)
						return std::unexpected(structure.error());

					if (IsMdk())
						return Value{ std::format("ScriptRuntime::Cast<{}>({}, \"{}\")", GameTypes::CppName(**structure), pointer, GameTypes::ClassName(**structure)), MakeType(Kind::Object, *structure) };

					return Value{ std::format("ScriptRuntime::Cast<{}>({})", GameTypes::CppName(**structure), pointer), MakeType(Kind::Object, *structure) };
				}

				return Fail(call.line, std::format("{} has no method {} with {} arguments", TypeName(object->type), method, argumentCount));
			}

			static bool IsSimple(const std::string& code)
			{
				return std::ranges::all_of(code, [](const char character) { return std::isalnum(static_cast<unsigned char>(character)) || character == '_' || character == ':' || character == '.' || character == '>' || character == '-'; });
			}

			static bool IsLogic(const Expression& expression)
			{
				return expression.kind == ExpressionKind::Binary && (expression.text == "and" || expression.text == "or");
			}

			static bool IsAlwaysTrue(const Value& value)
			{
				return value.type.kind == Kind::Integer || value.type.kind == Kind::Float || value.type.kind == Kind::String;
			}

			std::expected<Type, std::string> CommonType(const Type& first, const Type& second, const int line) const
			{
				const bool isPlain = first.kind == Kind::Nil || first.kind == Kind::Boolean || first.kind == Kind::Integer || first.kind == Kind::Float || first.kind == Kind::String || first.kind == Kind::Object;

				if (isPlain && IsAssignable(first, second))
					return first;

				if (isPlain && IsAssignable(second, first))
					return second;

				return Fail(line, std::format("this gives {} or {}, but a value in an exported script has one type; use if", TypeName(first), TypeName(second)));
			}

			Result Choose(const std::string& condition, const Value& chosen, const Value& other, const int line) const
			{
				const auto type = CommonType(chosen.type, other.type, line);
				if (!type)
					return std::unexpected(type.error());

				const auto codeOf = [&](const Value& value) { return type->kind == Kind::Integer ? IntegerArgument(value) : *ConvertTo(value, *type, line, std::string()); };

				return Value{ std::format("({} ? {} : {})", condition, codeOf(chosen), codeOf(other)), *type };
			}

			Result ChooseObject(const Value& object, const Value& other, const int line) const
			{
				if (IsSimple(object.code))
					return Choose(std::format("{} != nullptr", object.code), object, other, line);

				auto choice = Choose("chosenObject != nullptr", Value{ "chosenObject", object.type }, other, line);
				if (!choice)
					return choice;

				choice->code = std::format("[&]() -> {} {{ const auto chosenObject = {}; return {}; }}()", CppType(choice->type), WithoutParentheses(object.code), WithoutParentheses(choice->code));

				return choice;
			}

			Result TranslateLogic(const Expression& expression)
			{
				const auto& leftExpression = *expression.operands[0];
				const auto& rightExpression = *expression.operands[1];
				const bool isAnd = expression.text == "and";

				if (!isAnd && leftExpression.kind == ExpressionKind::Binary && leftExpression.text == "and")
				{
					const auto chosen = TranslateExpression(*leftExpression.operands[1]);

					if (chosen && IsAlwaysTrue(*chosen))
					{
						const auto condition = TranslateCondition(*leftExpression.operands[0]);
						if (!condition)
							return std::unexpected(condition.error());

						const auto other = TranslateExpression(rightExpression);
						if (!other)
							return other;

						return Choose(*condition, *chosen, *other, expression.line);
					}
				}

				const auto left = TranslateExpression(leftExpression);
				if (!left)
					return left;

				const auto condition = Condition(*left, expression.line);
				if (!condition)
					return std::unexpected(condition.error());

				const auto right = TranslateExpression(rightExpression);
				if (!right)
					return right;

				if (right->type.kind == Kind::Boolean && (isAnd || left->type.kind == Kind::Boolean))
					return Value{ std::format("({} {} {})", *condition, isAnd ? "&&" : "||", WithoutParentheses(right->code)), MakeType(Kind::Boolean) };

				if (!isAnd && left->type.kind == Kind::Object)
					return ChooseObject(*left, *right, expression.line);

				if (isAnd && right->type.kind == Kind::Object)
					return Choose(*condition, *right, Value{ "nullptr", MakeType(Kind::Nil) }, expression.line);

				const auto leftType = isAnd ? std::string(left->type.kind == Kind::Boolean ? "false" : "nil") : TypeName(left->type);

				return Fail(expression.line, std::format("this gives {} or {}, but a value in an exported script has one type; use if{}", leftType, TypeName(right->type), isAnd ? ", or add a fallback with or" : ""));
			}

			Result TranslateUnary(const Expression& expression)
			{
				if (expression.text == "not" && IsLogic(*expression.operands.front()))
				{
					const auto condition = TranslateCondition(*expression.operands.front());
					if (!condition)
						return std::unexpected(condition.error());

					return Value{ std::format("!({})", *condition), MakeType(Kind::Boolean) };
				}

				auto operand = TranslateExpression(*expression.operands.front());
				if (!operand)
					return operand;

				if (expression.text == "not")
				{
					if (operand->type.kind == Kind::Object)
						return Value{ std::format("({} == nullptr)", operand->code), MakeType(Kind::Boolean) };

					auto condition = Condition(*operand, expression.line);
					if (!condition)
						return std::unexpected(condition.error());

					return Value{ IsSimple(*condition) ? "!" + *condition : std::format("!({})", *condition), MakeType(Kind::Boolean) };
				}

				if (expression.text == "-")
				{
					if (operand->type.kind != Kind::Integer && operand->type.kind != Kind::Float)
						return Fail(expression.line, std::format("can't negate {}", TypeName(operand->type)));

					if (operand->code.starts_with('-'))
						return Value{ std::format("-({})", operand->code), operand->type };

					return Value{ "-" + operand->code, operand->type, operand->isLiteral };
				}

				if (expression.text == "#")
				{
					if (operand->type.kind == Kind::Array)
						return Value{ std::format("static_cast<int64_t>({}.Num())", operand->code), MakeType(Kind::Integer) };

					if (operand->type.kind == Kind::String)
						return Value{ std::format("static_cast<int64_t>({}.size())", operand->code), MakeType(Kind::Integer) };

					return Fail(expression.line, std::format("# needs an array or a string, not {}", TypeName(operand->type)));
				}

				return Fail(expression.line, "bitwise operators aren't supported");
			}

			Result TranslateEquality(const Value& left, const Value& right, const std::string& symbol, const int line) const
			{
				const auto comparison = symbol == "==" ? "==" : "!=";

				const auto isPointer = [](const Value& value) { return value.type.kind == Kind::Object || value.type.kind == Kind::Nil; };

				const auto isNumber = [](const Value& value) { return value.type.kind == Kind::Integer || value.type.kind == Kind::Float; };

				if (isPointer(left) && isPointer(right))
				{
					const bool sameHierarchy =
						left.type.kind == Kind::Nil || right.type.kind == Kind::Nil || GameTypes::Inherits(*left.type.structure, *right.type.structure) || GameTypes::Inherits(*right.type.structure, *left.type.structure);

					if (sameHierarchy)
						return Value{ std::format("({} {} {})", left.code, comparison, right.code), MakeType(Kind::Boolean) };

					return Value{ std::format("(reinterpret_cast<uintptr_t>({}) {} reinterpret_cast<uintptr_t>({}))", left.code, comparison, right.code), MakeType(Kind::Boolean) };
				}

				const bool sameKind = left.type.kind == right.type.kind && (left.type.kind == Kind::Boolean || left.type.kind == Kind::String);

				if (sameKind || (isNumber(left) && isNumber(right)))
					return Value{ std::format("({} {} {})", left.code, comparison, right.code), MakeType(Kind::Boolean) };

				return Fail(line, std::format("comparing {} with {} is always {}", TypeName(left.type), TypeName(right.type), symbol == "==" ? "false" : "true"));
			}

			Result TranslateBinary(const Expression& expression)
			{
				if (IsLogic(expression))
					return TranslateLogic(expression);

				const auto& symbol = expression.text;

				auto left = TranslateExpression(*expression.operands[0]);
				if (!left)
					return left;

				auto right = TranslateExpression(*expression.operands[1]);
				if (!right)
					return right;

				if (symbol == "==" || symbol == "~=")
					return TranslateEquality(*left, *right, symbol, expression.line);

				if (symbol == "..")
				{
					for (const auto* operand : { &*left, &*right })
					{
						if (operand->type.kind != Kind::String && operand->type.kind != Kind::Integer && operand->type.kind != Kind::Float)
							return Fail(expression.line, std::format("can't concatenate {}; use tostring()", TypeName(operand->type)));
					}

					auto leftText = TextOf(*left, expression.line);
					if (!leftText)
						return std::unexpected(leftText.error());

					auto rightText = TextOf(*right, expression.line);
					if (!rightText)
						return std::unexpected(rightText.error());

					const auto leftPart = left->isConcatenation ? WithoutParentheses(*leftText) : *leftText;
					const auto rightPart = right->isConcatenation ? WithoutParentheses(*rightText) : *rightText;

					return Value{ std::format("({} + {})", leftPart, rightPart), MakeType(Kind::String), false, true };
				}

				const bool isString = left->type.kind == Kind::String && right->type.kind == Kind::String;
				const bool isNumber = (left->type.kind == Kind::Integer || left->type.kind == Kind::Float) && (right->type.kind == Kind::Integer || right->type.kind == Kind::Float);
				const bool isInteger = left->type.kind == Kind::Integer && right->type.kind == Kind::Integer;

				if (symbol == "<" || symbol == "<=" || symbol == ">" || symbol == ">=")
				{
					if (!isString && !isNumber)
						return Fail(expression.line, std::format("can't compare {} with {}", TypeName(left->type), TypeName(right->type)));

					return Value{ std::format("({} {} {})", left->code, symbol, right->code), MakeType(Kind::Boolean) };
				}

				if (!isNumber)
				{
					if (symbol == "&" || symbol == "|" || symbol == "~" || symbol == "<<" || symbol == ">>")
						return Fail(expression.line, "bitwise operators aren't supported");

					return Fail(expression.line, std::format("can't use {} on {} and {}", symbol, TypeName(left->type), TypeName(right->type)));
				}

				const auto asDouble = [this](const Value& value) { return *ConvertTo(value, MakeType(Kind::Float), 0, std::string()); };

				if (symbol == "+" || symbol == "-" || symbol == "*")
					return Value{ std::format("({} {} {})", left->code, symbol, right->code), MakeType(isInteger ? Kind::Integer : Kind::Float) };

				if (symbol == "/")
					return Value{ std::format("({} / {})", asDouble(*left), right->code), MakeType(Kind::Float) };

				if (symbol == "^")
					return Value{ std::format("std::pow({}, {})", asDouble(*left), asDouble(*right)), MakeType(Kind::Float) };

				if (symbol == "//")
				{
					if (isInteger)
						return Value{ std::format("ScriptRuntime::FloorDivide({}, {})", IntegerArgument(*left), IntegerArgument(*right)), MakeType(Kind::Integer) };

					return Value{ std::format("std::floor({} / {})", asDouble(*left), right->code), MakeType(Kind::Float) };
				}

				if (symbol == "%")
				{
					if (isInteger)
						return Value{ std::format("ScriptRuntime::Modulo({}, {})", IntegerArgument(*left), IntegerArgument(*right)), MakeType(Kind::Integer) };

					return Value{ std::format("ScriptRuntime::Modulo({}, {})", asDouble(*left), asDouble(*right)), MakeType(Kind::Float) };
				}

				return Fail(expression.line, "bitwise operators aren't supported");
			}

			const Reflection::Database& database;
			Target target;
			std::string scriptName;
			std::vector<std::string> errors;
			std::vector<FunctionInfo> functions;
			FunctionInfo* currentFunction = nullptr;
			std::vector<std::unordered_map<std::string, Variable>> scopes;
			std::unordered_set<std::string> usedNames;
			std::vector<std::string> parameterCppNames;
			std::string body;
			std::string runBody;
			int depth = 1;
		};

		constexpr const char* runtimeHelpers = R"(
	inline std::string Text(const std::string& text)
	{
		return text;
	}

	inline std::string Text(const bool value)
	{
		return value ? "true" : "false";
	}

	inline std::string Text(const int64_t value)
	{
		return std::to_string(value);
	}

	inline std::string Text(const double value)
	{
		char buffer[64];
		std::snprintf(buffer, sizeof(buffer), "%.14g", value);

		std::string text = buffer;

		if (text.find_first_of(".eni") == std::string::npos)
			text += ".0";

		return text;
	}

	inline std::string AddressText(const char* typeName, const uintptr_t address)
	{
		return std::format("{} 0x{:X}", typeName, address);
	}

	template <typename T>
	std::string ObjectText(const char* typeName, const T* object)
	{
		if (!object)
			return "nil";

		return AddressText(typeName, reinterpret_cast<uintptr_t>(object));
	}

	inline std::string Hex(const int64_t value, const int64_t width = 0)
	{
		return std::format("0x{:0{}X}", static_cast<uint64_t>(value), width);
	}

	inline int64_t FloorDivide(const int64_t left, const int64_t right)
	{
		const int64_t quotient = left / right;

		return left % right != 0 && (left < 0) != (right < 0) ? quotient - 1 : quotient;
	}

	inline int64_t Modulo(const int64_t left, const int64_t right)
	{
		const int64_t remainder = left % right;

		return remainder != 0 && (remainder < 0) != (right < 0) ? remainder + right : remainder;
	}

	inline double Modulo(const double left, const double right)
	{
		const double remainder = std::fmod(left, right);

		return remainder != 0.0 && (remainder < 0.0) != (right < 0.0) ? remainder + right : remainder;
	}
)";

		constexpr const char* MdkRuntimeFunctions = R"(
	inline UWorld* GetWorld()
	{
		const uint64_t moduleBase = GWorldRva ? Memory::ModuleBaseAddress(GWorldModule) : 0;

		if (moduleBase)
		{
			const uint64_t worldPointerAddress = moduleBase + GWorldRva;

			MDKDecryption::Initialize();

			return reinterpret_cast<UWorld*>(MDKDecryption::GWorld(Memory::Read<uint64_t>(worldPointerAddress), worldPointerAddress));
		}

		return MDKRuntime::Initialize() ? reinterpret_cast<UWorld*>(MDKRuntime::FindWorld()) : nullptr;
	}

	inline uint64_t AddressOf(const void* object)
	{
		return reinterpret_cast<uint64_t>(object);
	}

	inline std::string Name(const void* object)
	{
		return MDKRuntime::Initialize() ? MDKRuntime::NameOf(AddressOf(object)) : std::string();
	}

	inline std::string PathName(const void* object)
	{
		return MDKRuntime::Initialize() && object ? MDKRuntime::PathName(AddressOf(object)) : std::string();
	}

	inline bool IsA(const void* object, const std::string_view className)
	{
		return object && MDKRuntime::Initialize() && MDKRuntime::IsA(AddressOf(object), className);
	}

	template <typename T>
	T* Cast(const void* object, const std::string_view className)
	{
		return IsA(object, className) ? reinterpret_cast<T*>(AddressOf(object)) : nullptr;
	}

	template <typename T>
	T* FindObject(const std::string& pathName, const std::string_view className)
	{
		if (!MDKRuntime::Initialize())
			return nullptr;

		return Cast<T>(reinterpret_cast<const void*>(MDKRuntime::FindObject(pathName)), className);
	}

	inline std::string NameText(const FName& name)
	{
		if (!MDKRuntime::Initialize())
			return {};

		return MDKRuntime::ToString(MDKRuntime::DecodeName(reinterpret_cast<const uint8_t*>(&name)));
	}
)";

		constexpr const char* SdkGetWorld = R"(	inline UWorld* GetWorld()
	{
		const auto worldPointerAddress = static_cast<uintptr_t>(SDKDecryption::Memory::ModuleBaseAddress(Offsets::GWorldModule)) + Offsets::GWorld;

		SDKDecryption::Initialize();

		return reinterpret_cast<UWorld*>(SDKDecryption::GWorld(*reinterpret_cast<const uint64_t*>(worldPointerAddress), worldPointerAddress));
	}

)";

		constexpr const char* runtimeIncludes = R"(
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <limits>
#include <ostream>
#include <string>
#include <string_view>
)";
	}

	std::string ScriptName(const std::filesystem::path& scriptPath)
	{
		auto name = Identifier::Sanitize(scriptPath.stem().string());

		if (name.empty())
			name = "Script";

		if (reservedNames.contains(name))
			name += "Script";

		return name;
	}

	std::expected<std::string, std::string> Export(const std::string_view source, const Reflection::Database& database, const Target target, const std::string& scriptName)
	{
		auto chunk = LuaSyntax::Parse(source);
		if (!chunk)
			return std::unexpected(chunk.error());

		Translator translator(database, target, scriptName);

		return translator.Translate(*chunk);
	}

	std::string Runtime(const Target target, const uint64_t gWorldRva, const std::string& gWorldModule)
	{
		std::string runtime = "#pragma once\n\n";

		if (target == Target::Mdk)
		{
			runtime += "#include \"../MDKImports.h\"\n";
			runtime += runtimeIncludes;
			runtime += "\nnamespace ScriptRuntime\n{\n";
			runtime += std::format("\tinline constexpr uint64_t GWorldRva = 0x{:X};\n", gWorldRva);
			runtime += std::format("\tinline constexpr const char* GWorldModule = \"{}\";\n", gWorldModule);
			runtime += MdkRuntimeFunctions;
		}
		else
		{
			runtime += "#include \"../SDK.h\"\n#include \"../SDK/Decryption.h\"\n#include \"../SDK/Offsets.h\"\n";
			runtime += runtimeIncludes;
			runtime += "\nnamespace ScriptRuntime\n{\n";
			runtime += SdkGetWorld;
			runtime += "\ttemplate <typename T>\n\tT* Cast(UObject* object)\n\t{\n\t\treturn object && object->IsA(T::StaticClass()) ? static_cast<T*>(object) : nullptr;\n\t}\n\n";
			runtime += "\ttemplate <typename T>\n\tT* FindObject(const std::string& pathName)\n\t{\n\t\treturn Cast<T>(UObject::FindObjectByPath(pathName));\n\t}\n\n";
			runtime += "\tinline std::string Text(const FString& text)\n\t{\n\t\treturn text.IsValid() ? text.ToString() : std::string();\n\t}\n";
		}

		runtime += runtimeHelpers;
		runtime += "}\n";

		return runtime;
	}

	std::expected<std::vector<std::filesystem::path>, std::string> Write(const std::string_view source, const Reflection::Database& database, const std::filesystem::path& projectDirectory, const WriteRequest& request)
	{
		std::vector<std::pair<Target, std::filesystem::path>> targets;

		if (request.mdk)
			targets.emplace_back(Target::Mdk, projectDirectory / "MDK" / "Scripts");

		if (request.sdk)
			targets.emplace_back(Target::Sdk, projectDirectory / SdkGenerator::OutputFolderName(FeatureFlags::Sdk::ExperimentalInternal) / "Scripts");

		if (auto chunk = LuaSyntax::Parse(source); !chunk)
			return std::unexpected(chunk.error() + "\n");

		std::vector<std::pair<std::filesystem::path, std::string>> files;
		std::string errors;

		for (const auto& [target, directory] : targets)
		{
			auto header = Export(source, database, target, request.scriptName);

			if (!header)
			{
				errors += std::format("{}:\n{}", target == Target::Mdk ? "MDK" : "Internal SDK", header.error());

				if (!errors.ends_with('\n'))
					errors += '\n';
				continue;
			}

			files.emplace_back(directory / (request.scriptName + ".hpp"), std::move(*header));
			files.emplace_back(directory / "ScriptRuntime.hpp", Runtime(target, request.gWorldRva, request.gWorldModule));
		}

		if (!errors.empty())
			return std::unexpected(errors);

		std::vector<std::filesystem::path> written;

		for (const auto& [path, content] : files)
		{
			std::error_code errorCode;
			std::filesystem::create_directories(path.parent_path(), errorCode);

			std::ofstream file(path, std::ios::binary);
			file << content;

			if (!file)
				return std::unexpected("Couldn't write " + path.string());

			written.push_back(path);
		}

		return written;
	}
}
