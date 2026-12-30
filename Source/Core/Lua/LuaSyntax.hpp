#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace LuaSyntax
{
	struct Statement;

	enum class ExpressionKind
	{
		Nil,
		True,
		False,
		Integer,
		Float,
		String,
		Name,
		Field,
		Index,
		Call,
		MethodCall,
		Unary,
		Binary,
		Function,
		Table,
	};

	struct Expression
	{
		ExpressionKind kind = ExpressionKind::Nil;
		int line = 0;
		std::string text;
		int64_t integer = 0;
		double number = 0.0;
		std::vector<std::unique_ptr<Expression>> operands;
		std::vector<std::unique_ptr<Expression>> keys;
		std::shared_ptr<Statement> function;
	};

	using ExpressionPointer = std::unique_ptr<Expression>;

	enum class StatementKind
	{
		Local,
		Assign,
		Call,
		If,
		While,
		NumericFor,
		GenericFor,
		Do,
		Function,
		Return,
		Break,
	};

	using Block = std::vector<std::unique_ptr<Statement>>;

	struct Statement
	{
		StatementKind kind = StatementKind::Do;
		int line = 0;
		int lastLine = 0;
		std::vector<std::string> annotations;
		std::vector<std::string> names;
		std::vector<ExpressionPointer> targets;
		std::vector<ExpressionPointer> values;
		std::vector<Block> blocks;
	};

	[[nodiscard]] std::expected<Block, std::string> Parse(std::string_view source);
}
