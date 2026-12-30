#pragma once

#include "Core/Lua/DecryptionTranslator.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace DecryptionTranslator
{
	struct ValueType
	{
		Type kind = Type::Integer;
		std::vector<ValueType> parts;
		std::vector<std::string> fields;

		ValueType() = default;

		ValueType(const Type kind) : kind(kind) {}

		[[nodiscard]] static ValueType TableOf(ValueType key, ValueType value)
		{
			ValueType table(Type::Table);
			table.parts = { std::move(key), std::move(value) };

			return table;
		}

		[[nodiscard]] const ValueType& Key() const { return parts.front(); }

		[[nodiscard]] const ValueType& Element() const { return parts.back(); }

		[[nodiscard]] bool IsHandle() const { return kind == Type::Table || kind == Type::Record; }

		[[nodiscard]] bool IsCopyable() const { return kind == Type::Integer || kind == Type::Boolean; }

		[[nodiscard]] bool operator==(const ValueType&) const = default;
	};

	[[nodiscard]] std::string RecordName(const ValueType& record);

	struct Variable
	{
		std::string code;
		ValueType type;
		bool isShared = false;
		bool isConstant = false;
	};

	struct Parameter
	{
		std::string code;
		ValueType type;
		bool isUsed = true;
	};

	struct Loop
	{
		std::string variable;
		std::string start;
		std::string limitName;
		std::string limit;
		int64_t step = 1;
		bool isUnsigned = false;
	};

	struct Iteration
	{
		std::string key;
		std::string value;
		std::string table;
		bool isOrdered = false;
	};

	class Dialect
	{
	public:
		virtual ~Dialect() = default;

		[[nodiscard]] virtual std::span<const std::string_view> ReservedNames() const = 0;
		[[nodiscard]] virtual std::string TypeName(const ValueType& type) const = 0;
		[[nodiscard]] virtual bool HasPlainLiterals() const { return false; }

		[[nodiscard]] virtual std::string Integer(const std::string& text) const = 0;
		[[nodiscard]] virtual std::string Zero() const { return Integer("0"); }
		[[nodiscard]] virtual std::string AllBits() const = 0;
		[[nodiscard]] virtual std::string Text(const std::string& text) const = 0;
		[[nodiscard]] virtual std::string Table(const ValueType& type, const std::string& elements) const = 0;
		[[nodiscard]] virtual std::string KeyedTable(const ValueType& type, const std::vector<std::pair<std::string, std::string>>& entries) const = 0;
		[[nodiscard]] virtual std::string Record(const ValueType& type, const std::vector<std::string>& values) const = 0;
		[[nodiscard]] virtual std::string RecordDefinition(const ValueType& type) const = 0;
		[[nodiscard]] virtual std::string Null(const ValueType& type) const = 0;

		[[nodiscard]] virtual std::string Value(const Variable& variable) const { return variable.code; }
		[[nodiscard]] virtual std::string Place(const Variable& variable) const { return variable.code; }
		[[nodiscard]] virtual std::string Borrowed(const Variable& variable) const { return variable.code; }
		[[nodiscard]] virtual std::string Borrowed(const std::string& code) const { return code; }

		[[nodiscard]] virtual std::string First(const std::string& values) const = 0;
		[[nodiscard]] virtual std::string Entry(const std::string& table, const std::string& key) const { return table + ".Get(" + key + ")"; }
		[[nodiscard]] virtual std::string HasEntry(const std::string& table, const std::string& key) const { return table + ".Has(" + key + ")"; }
		[[nodiscard]] virtual std::string TableLength(const std::string& table) const { return table + ".Length()"; }
		[[nodiscard]] virtual std::string TextLength(const std::string& text) const = 0;
		[[nodiscard]] virtual std::string Field(const std::string& record, const std::string& field) const = 0;
		[[nodiscard]] virtual std::string Present(const std::string& handle) const = 0;

		[[nodiscard]] virtual std::string Negated(const std::string& value, bool isConstant) const = 0;
		[[nodiscard]] virtual std::string Inverted(const std::string& value) const { return "(~" + value + ")"; }
		[[nodiscard]] virtual std::string Not(const std::string& condition) const { return "!" + condition; }
		[[nodiscard]] virtual std::string Arithmetic(char operation, const std::string& left, const std::string& right, bool isConstant) const = 0;
		[[nodiscard]] virtual std::string Shifted(const std::string& value, const std::string& operation, int64_t count) const = 0;
		[[nodiscard]] virtual std::string Equal(Type type, const std::string& left, const std::string& right, bool isEqual) const = 0;
		[[nodiscard]] virtual std::string Compared(const std::string& operation, const std::string& left, const std::string& right) const = 0;
		[[nodiscard]] virtual std::string Logical(bool isAnd, const std::string& left, const std::string& right) const = 0;
		[[nodiscard]] virtual std::string Chosen(const ValueType& type, const std::string& condition, const std::string& whenTrue, const std::string& whenFalse) const = 0;
		[[nodiscard]] virtual std::string IntegerText(const std::string& value) const = 0;
		[[nodiscard]] virtual std::string Joined(const std::string& left, const std::string& right) const = 0;

		[[nodiscard]] virtual std::string Helper(std::string_view name, const std::string& arguments) const { return std::string(name) + "(" + arguments + ")"; }
		[[nodiscard]] virtual std::string SizedHelper(std::string_view name, const std::string& bits, const std::string& arguments) const = 0;
		[[nodiscard]] virtual std::string Characters(const std::string& characters) const = 0;
		[[nodiscard]] virtual std::string Read(const std::string& bits, bool isSigned, const std::string& address) const = 0;
		[[nodiscard]] virtual std::string ModuleBase(const std::string* name) const = 0;

		[[nodiscard]] virtual std::string SharedVariable(const Variable& variable) const = 0;
		[[nodiscard]] virtual std::string SharedInteger(const Variable& variable) const { return SharedVariable(variable); }
		[[nodiscard]] virtual std::string Constant(const Variable& variable, const std::string& value) const = 0;
		[[nodiscard]] virtual std::string FunctionName(const std::string& name) const { return name; }
		[[nodiscard]] virtual std::string Function(const std::string& name, const std::vector<Parameter>& parameters, const std::vector<ValueType>& returns, const std::string& body) const = 0;

		[[nodiscard]] virtual std::string Declared(const Variable& variable, const std::string& value) const = 0;
		[[nodiscard]] virtual std::string DeclaredInput(const Variable& variable, const std::string& value) const { return Declared(variable, value); }
		[[nodiscard]] virtual std::string DeclaredTogether(const std::vector<Variable>& variables, const std::string& values) const = 0;
		[[nodiscard]] virtual std::string Assigned(const Variable& variable, const std::string& value) const { return variable.code + " = " + value + ";"; }
		[[nodiscard]] virtual std::string AssignedTogether(const std::vector<Variable>& variables, const std::string& values, size_t valueCount) const = 0;
		[[nodiscard]] virtual std::string EntryAssigned(const std::string& table, const std::string& key, const std::string& value) const { return table + ".Set(" + key + ", " + value + ");"; }
		[[nodiscard]] virtual std::string EntryErased(const std::string& table, const std::string& key) const { return table + ".Erase(" + key + ");"; }
		[[nodiscard]] virtual std::string FieldAssigned(const std::string& record, const std::string& field, const std::string& value) const = 0;
		[[nodiscard]] virtual std::string Evaluated(const std::string& code) const { return code + ";"; }

		[[nodiscard]] virtual std::string If(const std::string& indent, const std::string& condition) const = 0;
		[[nodiscard]] virtual std::string ElseIf(const std::string& indent, const std::string& condition) const = 0;
		[[nodiscard]] virtual std::string Else(const std::string& indent) const = 0;
		[[nodiscard]] virtual std::string While(const std::string& indent, const std::string& condition) const = 0;
		[[nodiscard]] virtual std::string For(const std::string& indent, const Loop& loop) const = 0;
		[[nodiscard]] virtual std::string ForEach(const std::string& indent, const Iteration& iteration) const = 0;
		[[nodiscard]] virtual std::string Do(const std::string& indent) const { return indent + "{\n"; }
		[[nodiscard]] virtual std::string End(const std::string& indent) const { return indent + "}\n"; }
		[[nodiscard]] virtual std::string Break() const { return "break;"; }
		[[nodiscard]] virtual std::string Return(const std::vector<std::string>& values) const = 0;
		[[nodiscard]] virtual std::string ReturnDefault(const std::vector<ValueType>& types) const = 0;

		[[nodiscard]] virtual std::string_view HelperFunctions() const = 0;
	};

	[[nodiscard]] const Dialect& DialectOf(Language language);

	[[nodiscard]] const Dialect& CppDialect();

	[[nodiscard]] const Dialect& RustDialect();

	[[nodiscard]] const Dialect& CSharpDialect();

	[[nodiscard]] const Dialect& LuaDialect();
}
