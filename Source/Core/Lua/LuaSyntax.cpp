#include "Core/Base/TextHelpers.hpp"
#include "Core/Lua/LuaSyntax.hpp"

#include <array>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <format>
#include <map>
#include <stdexcept>
#include <utility>

namespace LuaSyntax
{
	namespace
	{
		constexpr int unaryPriority = 12;

		enum class TokenKind
		{
			Name,
			Keyword,
			Integer,
			Float,
			String,
			Symbol,
			End,
		};

		struct Token
		{
			TokenKind kind = TokenKind::End;
			std::string text;
			int line = 1;
			int64_t integer = 0;
			double number = 0.0;
		};

		struct BinaryPriority
		{
			std::string_view symbol;
			int left = 0;
			int right = 0;
		};

		constexpr std::array keywords{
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

		constexpr std::array<std::string_view, 21> symbols{
			"...",
			"..",
			"==",
			"~=",
			"<=",
			">=",
			"//",
			"::",
			"<<",
			">>",
			"+",
			"-",
			"*",
			"/",
			"%",
			"^",
			"#",
			"<",
			">",
			"=",
			"~",
		};

		constexpr std::array binaryPriorities{
			BinaryPriority{ "+", 10, 10 },
			BinaryPriority{ "-", 10, 10 },
			BinaryPriority{ "*", 11, 11 },
			BinaryPriority{ "%", 11, 11 },
			BinaryPriority{ "/", 11, 11 },
			BinaryPriority{ "//", 11, 11 },
			BinaryPriority{ "^", 14, 13 },
			BinaryPriority{ "..", 9, 8 },
			BinaryPriority{ "==", 3, 3 },
			BinaryPriority{ "~=", 3, 3 },
			BinaryPriority{ "<", 3, 3 },
			BinaryPriority{ "<=", 3, 3 },
			BinaryPriority{ ">", 3, 3 },
			BinaryPriority{ ">=", 3, 3 },
			BinaryPriority{ "and", 2, 2 },
			BinaryPriority{ "or", 1, 1 },
			BinaryPriority{ "&", 6, 6 },
			BinaryPriority{ "|", 4, 4 },
			BinaryPriority{ "~", 5, 5 },
			BinaryPriority{ "<<", 7, 7 },
			BinaryPriority{ ">>", 7, 7 },
		};

		class SyntaxError : public std::runtime_error
		{
		public:
			SyntaxError(const int line, const std::string& message) : std::runtime_error(std::format("line {}: {}", line, message)) {}
		};

		class Lexer
		{
		public:
			explicit Lexer(const std::string_view source) : source(source) {}

			std::vector<Token> Tokenize()
			{
				std::vector<Token> tokens;

				while (true)
				{
					SkipSpaceAndComments();

					if (position >= source.size())
					{
						tokens.push_back({ .kind = TokenKind::End, .line = line });
						return tokens;
					}

					tokens.push_back(Next());
				}
			}

			[[nodiscard]] const std::map<int, std::string>& Annotations() const { return annotations; }

		private:
			[[nodiscard]] char Peek(const size_t ahead = 0) const { return position + ahead < source.size() ? source[position + ahead] : '\0'; }

			char Advance()
			{
				const char character = source[position++];

				if (character == '\n')
					line++;

				return character;
			}

			int LongBracketLevel() const
			{
				if (Peek() != '[')
					return -1;

				size_t offset = 1;

				while (Peek(offset) == '=')
					offset++;

				return Peek(offset) == '[' ? static_cast<int>(offset - 1) : -1;
			}

			std::string ReadLongBracket(const int level)
			{
				const int startLine = line;

				position += static_cast<size_t>(level) + 2;

				if (Peek() == '\r')
					Advance();

				if (Peek() == '\n')
					Advance();

				std::string text;

				while (position < source.size())
				{
					if (Peek() == ']')
					{
						size_t offset = 1;

						while (Peek(offset) == '=')
							offset++;

						if (Peek(offset) == ']' && static_cast<int>(offset - 1) == level)
						{
							position += offset + 1;
							return text;
						}
					}

					text += Advance();
				}

				throw SyntaxError(startLine, "unfinished long string or comment");
			}

			void SkipSpaceAndComments()
			{
				while (position < source.size())
				{
					const char character = Peek();

					if (std::isspace(static_cast<unsigned char>(character)))
					{
						Advance();
						continue;
					}

					if (character != '-' || Peek(1) != '-')
						return;

					const int commentLine = line;
					position += 2;

					if (const int level = LongBracketLevel(); level >= 0)
					{
						ReadLongBracket(level);
						continue;
					}

					std::string comment;

					while (position < source.size() && Peek() != '\n')
						comment += Advance();

					if (comment.starts_with("-@"))
						annotations[commentLine] = comment.substr(1);
				}
			}

			Token Next()
			{
				const char character = Peek();
				const int tokenLine = line;

				if (std::isalpha(static_cast<unsigned char>(character)) || character == '_')
				{
					std::string name;

					while (std::isalnum(static_cast<unsigned char>(Peek())) || Peek() == '_')
						name += Advance();

					const bool isKeyword = std::ranges::find(keywords, name) != keywords.end();

					return { .kind = isKeyword ? TokenKind::Keyword : TokenKind::Name, .text = std::move(name), .line = tokenLine };
				}

				if (std::isdigit(static_cast<unsigned char>(character)) || (character == '.' && std::isdigit(static_cast<unsigned char>(Peek(1)))))
					return ReadNumber();

				if (character == '"' || character == '\'')
					return ReadString();

				if (const int level = LongBracketLevel(); level >= 0)
					return { .kind = TokenKind::String, .text = ReadLongBracket(level), .line = tokenLine };

				for (const auto symbol : symbols)
				{
					if (source.substr(position).starts_with(symbol))
					{
						position += symbol.size();
						return { .kind = TokenKind::Symbol, .text = std::string(symbol), .line = tokenLine };
					}
				}

				if (std::string_view("()[]{};:,.&|").contains(character))
				{
					Advance();
					return { .kind = TokenKind::Symbol, .text = std::string(1, character), .line = tokenLine };
				}

				throw SyntaxError(tokenLine, std::format("unexpected character '{}'", character));
			}

			Token ReadNumber()
			{
				const int tokenLine = line;
				const size_t start = position;

				if (Peek() == '0' && (Peek(1) == 'x' || Peek(1) == 'X'))
				{
					position += 2;

					while (std::isxdigit(static_cast<unsigned char>(Peek())))
						position++;

					const auto digits = source.substr(start + 2, position - start - 2);

					uint64_t value = 0;
					const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value, 16);

					if (digits.empty() || error != std::errc() || end != digits.data() + digits.size() || std::isalnum(static_cast<unsigned char>(Peek())) || Peek() == '.')
						throw SyntaxError(tokenLine, "malformed hexadecimal number");

					return { .kind = TokenKind::Integer, .text = std::string(source.substr(start, position - start)), .line = tokenLine, .integer = static_cast<int64_t>(value) };
				}

				bool isFloat = false;

				while (std::isdigit(static_cast<unsigned char>(Peek())))
					position++;

				if (Peek() == '.')
				{
					isFloat = true;
					position++;

					while (std::isdigit(static_cast<unsigned char>(Peek())))
						position++;
				}

				if (Peek() == 'e' || Peek() == 'E')
				{
					isFloat = true;
					position++;

					if (Peek() == '+' || Peek() == '-')
						position++;

					while (std::isdigit(static_cast<unsigned char>(Peek())))
						position++;
				}

				if (std::isalpha(static_cast<unsigned char>(Peek())) || Peek() == '_')
					throw SyntaxError(tokenLine, "malformed number");

				const std::string text(source.substr(start, position - start));

				if (!isFloat)
				{
					int64_t value = 0;
					const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);

					if (error == std::errc())
						return { .kind = TokenKind::Integer, .text = text, .line = tokenLine, .integer = value };
				}

				return { .kind = TokenKind::Float, .text = text, .line = tokenLine, .number = std::strtod(text.c_str(), nullptr) };
			}

			Token ReadString()
			{
				const int tokenLine = line;
				const char quote = Advance();

				std::string text;

				while (true)
				{
					if (position >= source.size() || Peek() == '\n')
						throw SyntaxError(tokenLine, "unfinished string");

					const char character = Advance();

					if (character == quote)
						return { .kind = TokenKind::String, .text = std::move(text), .line = tokenLine };

					if (character != '\\')
					{
						text += character;
						continue;
					}

					ReadEscape(text, tokenLine);
				}
			}

			void ReadEscape(std::string& text, const int tokenLine)
			{
				const char escaped = Advance();

				switch (escaped)
				{
				case 'n': text += '\n'; return;
				case 't': text += '\t'; return;
				case 'r': text += '\r'; return;
				case 'a': text += '\a'; return;
				case 'b': text += '\b'; return;
				case 'f': text += '\f'; return;
				case 'v': text += '\v'; return;
				case '\\': text += '\\'; return;
				case '"': text += '"'; return;
				case '\'': text += '\''; return;
				case '\n': text += '\n'; return;
				default: break;
				}

				if (escaped == 'x')
				{
					std::string digits{ Advance(), Advance() };

					text += static_cast<char>(std::stoi(digits, nullptr, 16));
					return;
				}

				if (escaped == 'u' && Peek() == '{')
				{
					Advance();

					std::string digits;

					while (position < source.size() && Peek() != '}')
						digits += Advance();

					Advance();

					TextHelpers::AppendUtf8(text, static_cast<uint32_t>(std::stoul(digits, nullptr, 16)));
					return;
				}

				if (std::isdigit(static_cast<unsigned char>(escaped)))
				{
					std::string digits(1, escaped);

					while (digits.size() < 3 && std::isdigit(static_cast<unsigned char>(Peek())))
						digits += Advance();

					text += static_cast<char>(std::stoi(digits));
					return;
				}

				throw SyntaxError(tokenLine, std::format("unknown escape \\{}", escaped));
			}

			std::string_view source;
			size_t position = 0;
			int line = 1;
			std::map<int, std::string> annotations;
		};

		class Parser
		{
		public:
			Parser(std::vector<Token> tokens, const std::map<int, std::string>& annotations) : tokens(std::move(tokens)), annotations(annotations) {}

			Block ParseChunk()
			{
				auto block = ParseBlock();

				if (Current().kind != TokenKind::End)
					throw SyntaxError(Current().line, std::format("'{}' was not expected here", Current().text));

				return block;
			}

		private:
			[[nodiscard]] const Token& Current() const { return tokens[index]; }

			[[nodiscard]] bool Is(const std::string_view text) const
			{
				const auto& token = Current();

				return (token.kind == TokenKind::Symbol || token.kind == TokenKind::Keyword) && token.text == text;
			}

			Token Take()
			{
				previousLine = tokens[index].line;

				return tokens[index++];
			}

			bool Accept(const std::string_view text)
			{
				if (!Is(text))
					return false;

				Take();
				return true;
			}

			void Expect(const std::string_view text, const std::string_view context)
			{
				if (!Accept(text))
					throw SyntaxError(Current().line, std::format("'{}' expected {}", text, context));
			}

			std::string ExpectName(const std::string_view context)
			{
				if (Current().kind != TokenKind::Name)
					throw SyntaxError(Current().line, std::format("a name was expected {}", context));

				return Take().text;
			}

			[[nodiscard]] bool BlockEnds() const { return Current().kind == TokenKind::End || Is("end") || Is("else") || Is("elseif") || Is("until"); }

			std::vector<std::string> AnnotationsBefore(const int line) const
			{
				std::vector<std::string> found;

				for (int annotationLine = line - 1; annotations.contains(annotationLine); annotationLine--)
					found.insert(found.begin(), annotations.at(annotationLine));

				return found;
			}

			Block ParseBlock()
			{
				Block block;

				while (!BlockEnds())
				{
					if (Accept(";"))
						continue;

					const bool isReturn = Is("return");

					auto statement = ParseStatement();
					statement->lastLine = previousLine;

					block.push_back(std::move(statement));

					if (isReturn)
					{
						Accept(";");

						if (!BlockEnds())
							throw SyntaxError(Current().line, "return has to be the last statement of a block");
					}
				}

				return block;
			}

			std::unique_ptr<Statement> NewStatement(const StatementKind kind, const int line) const
			{
				auto statement = std::make_unique<Statement>();
				statement->kind = kind;
				statement->line = line;
				statement->annotations = AnnotationsBefore(line);

				return statement;
			}

			std::unique_ptr<Statement> ParseStatement()
			{
				const int line = Current().line;

				if (Accept("if"))
					return ParseIf(line);

				if (Accept("while"))
				{
					auto statement = NewStatement(StatementKind::While, line);
					statement->values.push_back(ParseExpression());

					Expect("do", "after the while condition");

					statement->blocks.push_back(ParseBlock());

					Expect("end", "to close the while loop");
					return statement;
				}

				if (Accept("do"))
				{
					auto statement = NewStatement(StatementKind::Do, line);
					statement->blocks.push_back(ParseBlock());

					Expect("end", "to close the do block");
					return statement;
				}

				if (Accept("for"))
					return ParseFor(line);

				if (Accept("function"))
					return ParseFunction(line);

				if (Accept("local"))
				{
					if (Accept("function"))
						return ParseFunction(line);

					return ParseLocal(line);
				}

				if (Accept("return"))
				{
					auto statement = NewStatement(StatementKind::Return, line);

					if (!BlockEnds() && !Is(";"))
						statement->values = ParseExpressionList();

					return statement;
				}

				if (Accept("break"))
					return NewStatement(StatementKind::Break, line);

				if (Is("repeat") || Is("goto") || Is("::"))
					throw SyntaxError(line, std::format("'{}' isn't supported in exported scripts", Current().text));

				return ParseExpressionStatement(line);
			}

			std::unique_ptr<Statement> ParseIf(const int line)
			{
				auto statement = NewStatement(StatementKind::If, line);

				statement->values.push_back(ParseExpression());
				Expect("then", "after the if condition");
				statement->blocks.push_back(ParseBlock());

				while (Accept("elseif"))
				{
					statement->values.push_back(ParseExpression());
					Expect("then", "after the elseif condition");
					statement->blocks.push_back(ParseBlock());
				}

				if (Accept("else"))
					statement->blocks.push_back(ParseBlock());

				Expect("end", "to close the if statement");
				return statement;
			}

			std::unique_ptr<Statement> ParseFor(const int line)
			{
				const auto firstName = ExpectName("after for");

				if (Accept("="))
				{
					auto statement = NewStatement(StatementKind::NumericFor, line);
					statement->names.push_back(firstName);
					statement->values.push_back(ParseExpression());

					Expect(",", "after the start of the for loop");
					statement->values.push_back(ParseExpression());

					if (Accept(","))
						statement->values.push_back(ParseExpression());

					Expect("do", "after the for loop range");
					statement->blocks.push_back(ParseBlock());

					Expect("end", "to close the for loop");
					return statement;
				}

				auto statement = NewStatement(StatementKind::GenericFor, line);
				statement->names.push_back(firstName);

				while (Accept(","))
					statement->names.push_back(ExpectName("in the for loop variables"));

				Expect("in", "in the for loop");
				statement->values = ParseExpressionList();

				Expect("do", "after the for loop");
				statement->blocks.push_back(ParseBlock());

				Expect("end", "to close the for loop");
				return statement;
			}

			std::unique_ptr<Statement> ParseFunction(const int line)
			{
				auto statement = NewStatement(StatementKind::Function, line);
				statement->names.push_back(ExpectName("after function"));

				if (Is(".") || Is(":"))
					throw SyntaxError(line, "only plain function names are supported");

				ParseFunctionBody(*statement);

				return statement;
			}

			void ParseFunctionBody(Statement& statement)
			{
				Expect("(", "before the parameters");

				if (!Is(")"))
				{
					do
					{
						if (Is("..."))
							throw SyntaxError(Current().line, "variable arguments aren't supported");

						statement.names.push_back(ExpectName("in the parameter list"));
					} while (Accept(","));
				}

				Expect(")", "after the parameters");
				statement.blocks.push_back(ParseBlock());

				Expect("end", "to close the function");
			}

			ExpressionPointer ParseFunctionExpression(const int line)
			{
				auto expression = MakeExpression(ExpressionKind::Function, line);
				expression->function = NewStatement(StatementKind::Function, line);

				ParseFunctionBody(*expression->function);

				return expression;
			}

			ExpressionPointer ParseTable()
			{
				auto table = MakeExpression(ExpressionKind::Table, Current().line);

				Expect("{", "to open the table");

				while (!Accept("}"))
				{
					const bool hasNameKey = Current().kind == TokenKind::Name && index + 1 < tokens.size() && tokens[index + 1].text == "=";

					ExpressionPointer key;

					if (hasNameKey)
					{
						key = MakeExpression(ExpressionKind::String, Current().line);
						key->text = ExpectName("as the table key");

						Expect("=", "after the table key");
					}
					else if (Accept("["))
					{
						key = ParseExpression();

						Expect("]", "to close the table key");
						Expect("=", "after the table key");
					}

					table->keys.push_back(std::move(key));
					table->operands.push_back(ParseExpression());

					if (!Accept(",") && !Accept(";"))
					{
						Expect("}", "to close the table");
						break;
					}
				}

				return table;
			}

			std::unique_ptr<Statement> ParseLocal(const int line)
			{
				auto statement = NewStatement(StatementKind::Local, line);

				do
				{
					statement->names.push_back(ExpectName("after local"));

					if (Accept("<"))
					{
						const auto attribute = ExpectName("as the variable attribute");

						if (attribute != "const")
							throw SyntaxError(line, std::format("the attribute <{}> isn't supported", attribute));

						Expect(">", "after the attribute");
					}
				} while (Accept(","));

				if (Accept("="))
					statement->values = ParseExpressionList();

				return statement;
			}

			std::unique_ptr<Statement> ParseExpressionStatement(const int line)
			{
				auto first = ParseSuffixedExpression();

				if (Is("=") || Is(","))
				{
					auto statement = NewStatement(StatementKind::Assign, line);
					statement->targets.push_back(std::move(first));

					while (Accept(","))
						statement->targets.push_back(ParseSuffixedExpression());

					Expect("=", "in the assignment");
					statement->values = ParseExpressionList();

					for (const auto& target : statement->targets)
					{
						if (target->kind != ExpressionKind::Name && target->kind != ExpressionKind::Field && target->kind != ExpressionKind::Index)
							throw SyntaxError(target->line, "this can't be assigned to");
					}

					return statement;
				}

				if (first->kind != ExpressionKind::Call && first->kind != ExpressionKind::MethodCall)
					throw SyntaxError(line, "a statement has to be a call or an assignment");

				auto statement = NewStatement(StatementKind::Call, line);
				statement->values.push_back(std::move(first));

				return statement;
			}

			std::vector<ExpressionPointer> ParseExpressionList()
			{
				std::vector<ExpressionPointer> expressions;
				expressions.push_back(ParseExpression());

				while (Accept(","))
					expressions.push_back(ParseExpression());

				return expressions;
			}

			ExpressionPointer ParseExpression(const int limit = 0)
			{
				ExpressionPointer left;

				if (Is("not") || Is("-") || Is("#") || Is("~"))
				{
					const auto token = Take();

					auto unary = MakeExpression(ExpressionKind::Unary, token.line);
					unary->text = token.text;
					unary->operands.push_back(ParseExpression(unaryPriority));

					left = std::move(unary);
				}
				else
					left = ParseSimpleExpression();

				while (true)
				{
					const auto& token = Current();

					if (token.kind != TokenKind::Symbol && token.kind != TokenKind::Keyword)
						return left;

					const auto priority = std::ranges::find(binaryPriorities, token.text, &BinaryPriority::symbol);

					if (priority == binaryPriorities.end() || priority->left <= limit)
						return left;

					const auto operatorToken = Take();

					auto binary = MakeExpression(ExpressionKind::Binary, operatorToken.line);
					binary->text = operatorToken.text;
					binary->operands.push_back(std::move(left));
					binary->operands.push_back(ParseExpression(priority->right));

					left = std::move(binary);
				}
			}

			static ExpressionPointer MakeExpression(const ExpressionKind kind, const int line)
			{
				auto expression = std::make_unique<Expression>();
				expression->kind = kind;
				expression->line = line;

				return expression;
			}

			ExpressionPointer ParseSimpleExpression()
			{
				const auto& token = Current();

				switch (token.kind)
				{
				case TokenKind::Integer:
				{
					auto expression = MakeExpression(ExpressionKind::Integer, token.line);
					expression->integer = token.integer;
					expression->text = token.text;

					Take();
					return expression;
				}

				case TokenKind::Float:
				{
					auto expression = MakeExpression(ExpressionKind::Float, token.line);
					expression->number = token.number;
					expression->text = token.text;

					Take();
					return expression;
				}

				case TokenKind::String:
				{
					auto expression = MakeExpression(ExpressionKind::String, token.line);
					expression->text = token.text;

					Take();
					return expression;
				}

				default: break;
				}

				if (Accept("nil"))
					return MakeExpression(ExpressionKind::Nil, previousLine);

				if (Accept("true"))
					return MakeExpression(ExpressionKind::True, previousLine);

				if (Accept("false"))
					return MakeExpression(ExpressionKind::False, previousLine);

				if (Is("{"))
					return ParseTable();

				if (Accept("function"))
					return ParseFunctionExpression(previousLine);

				if (Is("..."))
					throw SyntaxError(token.line, "variable arguments aren't supported");

				return ParseSuffixedExpression();
			}

			ExpressionPointer ParsePrimaryExpression()
			{
				if (Current().kind == TokenKind::Name)
				{
					auto expression = MakeExpression(ExpressionKind::Name, Current().line);
					expression->text = Take().text;

					return expression;
				}

				if (Accept("("))
				{
					auto expression = ParseExpression();

					Expect(")", "to close the parenthesis");
					return expression;
				}

				throw SyntaxError(Current().line, Current().kind == TokenKind::End ? "the script ended unexpectedly" : std::format("'{}' was not expected here", Current().text));
			}

			ExpressionPointer ParseSuffixedExpression()
			{
				auto expression = ParsePrimaryExpression();

				while (true)
				{
					const int line = Current().line;

					if (Accept("."))
					{
						auto field = MakeExpression(ExpressionKind::Field, line);
						field->text = ExpectName("after '.'");
						field->operands.push_back(std::move(expression));

						expression = std::move(field);
					}
					else if (Accept("["))
					{
						auto indexExpression = MakeExpression(ExpressionKind::Index, line);
						indexExpression->operands.push_back(std::move(expression));
						indexExpression->operands.push_back(ParseExpression());

						Expect("]", "to close the index");

						expression = std::move(indexExpression);
					}
					else if (Accept(":"))
					{
						auto call = MakeExpression(ExpressionKind::MethodCall, line);
						call->text = ExpectName("after ':'");
						call->operands.push_back(std::move(expression));

						ParseArguments(*call);

						expression = std::move(call);
					}
					else if (Is("(") || Current().kind == TokenKind::String)
					{
						auto call = MakeExpression(ExpressionKind::Call, line);
						call->operands.push_back(std::move(expression));

						ParseArguments(*call);

						expression = std::move(call);
					}
					else
						return expression;
				}
			}

			void ParseArguments(Expression& call)
			{
				if (Current().kind == TokenKind::String)
				{
					auto argument = MakeExpression(ExpressionKind::String, Current().line);
					argument->text = Take().text;

					call.operands.push_back(std::move(argument));
					return;
				}

				if (Is("{"))
					throw SyntaxError(Current().line, "tables aren't supported in exported scripts");

				Expect("(", "for the call");

				if (Accept(")"))
					return;

				for (auto& argument : ParseExpressionList())
					call.operands.push_back(std::move(argument));

				Expect(")", "to close the call");
			}

			std::vector<Token> tokens;
			const std::map<int, std::string>& annotations;
			size_t index = 0;
			int previousLine = 1;
		};
	}

	std::expected<Block, std::string> Parse(const std::string_view source)
	{
		try
		{
			Lexer lexer(source);
			auto tokens = lexer.Tokenize();

			Parser parser(std::move(tokens), lexer.Annotations());

			return parser.ParseChunk();
		}
		catch (const std::exception& error)
		{
			return std::unexpected(std::string(error.what()));
		}
	}
}
