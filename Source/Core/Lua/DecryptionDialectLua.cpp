#include "Core/Lua/DecryptionDialect.hpp"

#include <array>
#include <format>

namespace DecryptionTranslator
{
	namespace
	{
		constexpr std::array<std::string_view, 40> reservedNames{
			"bit",
			"ffi",
			"Script",
			"Memory",
			"Layout",
			"Decryption",
			"tostring",
			"tonumber",
			"BasicTable",
			"CreateTable",
			"InitializeScript",
			"Signed",
			"Whole",
			"Number",
			"band",
			"bor",
			"bxor",
			"bnot",
			"lshift",
			"rshift",
			"RotateLeft",
			"RotateRight",
			"ByteSwap",
			"CarrylessMultiply",
			"CarrylessMultiplyHigh",
			"ShiftLeft",
			"ShiftRight",
			"FloorDivide",
			"FloorModulo",
			"MinimumInteger",
			"MaximumInteger",
			"ReadUnsigned",
			"ReadSigned",
			"ModuleBase",
			"IntegerText",
			"TextByte",
			"TextPart",
			"TextCharacters",
			"JoinText",
			"goto",
		};

		constexpr const char* helperFunctions = R"(
local band, bor, bxor, bnot, lshift, rshift = bit.band, bit.bor, bit.bxor, bit.bnot, bit.lshift, bit.rshift
local uint64, int64 = ffi.typeof("uint64_t"), ffi.typeof("int64_t")

local function Signed(value)
    return ffi.cast(int64, value)
end

local function Whole(number)
    return ffi.cast(uint64, ffi.cast(int64, number))
end

local function Number(value)
    return tonumber(Signed(value))
end

local BasicTable = {}
BasicTable.__index = BasicTable

local function tableKey(key)
    local number = tonumber(key)

    return number < 2 ^ 53 and number or tostring(key)
end

local function CreateTable(missing, ...)
    local values = { ... }
    local created = setmetatable({ entries = {}, count = #values, missing = missing }, BasicTable)

    for index, value in ipairs(values) do
        created.entries[index] = value
    end

    return created
end

function BasicTable:Get(key)
    local value = self.entries[tableKey(key)]

    if value == nil then
        return self.missing
    end

    return value
end

function BasicTable:Has(key)
    return self.entries[tableKey(key)] ~= nil
end

function BasicTable:Length()
    local length = self.count

    while length > 0 and self.entries[length] == nil do
        length = length - 1
    end

    return Whole(length)
end

function BasicTable:Set(key, value)
    key = tableKey(key)

    if self.entries[key] == nil then
        self.count = self.count + 1
    end

    self.entries[key] = value
end

function BasicTable:Erase(key)
    key = tableKey(key)

    if self.entries[key] ~= nil then
        self.count = self.count - 1
        self.entries[key] = nil
    end
end

local function widthMask(bits)
    return rshift(0xFFFFFFFFFFFFFFFFULL, 64 - bits)
end

local function RotateLeft(bits, value, count)
    local shift = tonumber(count % bits)
    value = band(value, widthMask(bits))

    if shift == 0 then
        return value
    end

    return band(bor(lshift(value, shift), rshift(value, bits - shift)), widthMask(bits))
end

local function RotateRight(bits, value, count)
    return RotateLeft(bits, value, bits - count % bits)
end

local function ByteSwap(bits, value)
    return rshift(bit.bswap(value), 64 - bits)
end

local function CarrylessMultiply(left, right)
    local product = 0ULL

    for index = 0, 63 do
        if band(rshift(right, index), 1) ~= 0 then
            product = bxor(product, lshift(left, index))
        end
    end

    return product
end

local function CarrylessMultiplyHigh(left, right)
    local product = 0ULL

    for index = 1, 63 do
        if band(rshift(right, index), 1) ~= 0 then
            product = bxor(product, rshift(left, 64 - index))
        end
    end

    return product
end

local function ShiftLeft(value, count)
    local signedCount = Signed(count)

    if signedCount <= -64 or signedCount >= 64 then
        return 0ULL
    end

    local shift = tonumber(signedCount)

    return shift >= 0 and lshift(value, shift) or rshift(value, -shift)
end

local function ShiftRight(value, count)
    return ShiftLeft(value, 0ULL - count)
end

local function FloorDivide(left, right)
    local dividend, divisor = Signed(left), Signed(right)

    if divisor == 0 then
        return 0ULL
    end

    if divisor == -1 then
        return 0ULL - left
    end

    local quotient = dividend / divisor

    if dividend % divisor ~= 0 and (dividend < 0) ~= (divisor < 0) then
        quotient = quotient - 1
    end

    return ffi.cast(uint64, quotient)
end

local function FloorModulo(left, right)
    local dividend, divisor = Signed(left), Signed(right)

    if divisor == 0 or divisor == -1 then
        return 0ULL
    end

    local remainder = dividend % divisor

    if remainder ~= 0 and (remainder < 0) ~= (divisor < 0) then
        remainder = remainder + divisor
    end

    return ffi.cast(uint64, remainder)
end

local function MinimumInteger(left, right)
    return Signed(left) < Signed(right) and left or right
end

local function MaximumInteger(left, right)
    return Signed(left) > Signed(right) and left or right
end

local function IntegerText(value)
    return (tostring(Signed(value)):gsub("LL$", ""))
end

local function TextByte(text, position)
    return Whole(text:byte(Number(position)) or 0)
end

local function TextPart(text, first, last)
    return text:sub(Number(first), Number(last))
end

local function TextCharacters(...)
    local characters = { ... }

    for index, character in ipairs(characters) do
        characters[index] = string.char(tonumber(band(character, 0xFF)))
    end

    return table.concat(characters)
end

local function JoinText(parts, separator)
    return table.concat(parts.entries, separator, 1, tonumber(parts:Length()))
end
)";

		class Lua final : public Dialect
		{
		public:
			[[nodiscard]] std::span<const std::string_view> ReservedNames() const override { return reservedNames; }

			[[nodiscard]] std::string TypeName(Type) const override { return {}; }

			[[nodiscard]] std::string Integer(const std::string& text) const override { return text + "ULL"; }

			[[nodiscard]] std::string AllBits() const override { return "0xFFFFFFFFFFFFFFFFULL"; }

			[[nodiscard]] std::string Text(const std::string& text) const override
			{
				std::string escaped;

				for (const auto character : text)
				{
					const auto byte = static_cast<unsigned char>(character);
					const bool isPlain = byte >= 0x20 && byte < 0x7F && character != '"' && character != '\\';

					escaped += isPlain ? std::string(1, character) : std::format("\\{:03d}", byte);
				}

				return std::format("\"{}\"", escaped);
			}

			[[nodiscard]] std::string Table(const Type type, const std::string& elements) const override { return std::format("CreateTable({}{}{})", type == Type::TextTable ? "\"\"" : "0ULL", elements.empty() ? "" : ", ", elements); }

			[[nodiscard]] std::string Place(const Variable& variable) const override { return (variable.isShared || variable.isConstant ? "Script." : "") + variable.code; }

			[[nodiscard]] std::string Value(const Variable& variable) const override { return Place(variable); }

			[[nodiscard]] std::string Borrowed(const Variable& variable) const override { return Place(variable); }

			[[nodiscard]] std::string First(const std::string& values) const override { return std::format("({})", values); }

			[[nodiscard]] std::string Entry(const std::string& table, const std::string& key) const override { return std::format("{}:Get({})", table, key); }

			[[nodiscard]] std::string HasEntry(const std::string& table, const std::string& key) const override { return std::format("{}:Has({})", table, key); }

			[[nodiscard]] std::string TableLength(const std::string& table) const override { return table + ":Length()"; }

			[[nodiscard]] std::string TextLength(const std::string& text) const override { return std::format("Whole(#{})", text); }

			[[nodiscard]] std::string Negated(const std::string& value, bool) const override { return std::format("(0ULL - {})", value); }

			[[nodiscard]] std::string Inverted(const std::string& value) const override { return std::format("bnot({})", value); }

			[[nodiscard]] std::string Not(const std::string& condition) const override { return std::format("(not {})", condition); }

			[[nodiscard]] std::string Arithmetic(const char operation, const std::string& left, const std::string& right, bool) const override
			{
				switch (operation)
				{
				case '&': return std::format("band({}, {})", left, right);
				case '|': return std::format("bor({}, {})", left, right);
				case '^': return std::format("bxor({}, {})", left, right);
				default: return std::format("({} {} {})", left, operation, right);
				}
			}

			[[nodiscard]] std::string Shifted(const std::string& value, const std::string& operation, const int64_t count) const override { return std::format("{}({}, {})", operation == "<<" ? "lshift" : "rshift", value, count); }

			[[nodiscard]] std::string Equal(Type, const std::string& left, const std::string& right, const bool isEqual) const override { return std::format("({} {} {})", left, isEqual ? "==" : "~=", right); }

			[[nodiscard]] std::string Compared(const std::string& operation, const std::string& left, const std::string& right) const override { return std::format("(Signed({}) {} Signed({}))", left, operation, right); }

			[[nodiscard]] std::string Logical(const bool isAnd, const std::string& left, const std::string& right) const override { return std::format("({} {} {})", left, isAnd ? "and" : "or", right); }

			[[nodiscard]] std::string Chosen(const Type type, const std::string& condition, const std::string& whenTrue, const std::string& whenFalse) const override
			{
				if (type == Type::Boolean)
					return std::format("(({0} and {1}) or (not {0} and {2}))", condition, whenTrue, whenFalse);

				return std::format("({} and {} or {})", condition, whenTrue, whenFalse);
			}

			[[nodiscard]] std::string IntegerText(const std::string& value) const override { return std::format("IntegerText({})", value); }

			[[nodiscard]] std::string Joined(const std::string& left, const std::string& right) const override { return std::format("({} .. {})", left, right); }

			[[nodiscard]] std::string SizedHelper(const std::string_view name, const std::string& bits, const std::string& arguments) const override { return std::format("{}({}, {})", name, bits, arguments); }

			[[nodiscard]] std::string Characters(const std::string& characters) const override { return std::format("TextCharacters({})", characters); }

			[[nodiscard]] std::string Read(const std::string& bits, const bool isSigned, const std::string& address) const override { return std::format("{}({}, {})", isSigned ? "ReadSigned" : "ReadUnsigned", bits, address); }

			[[nodiscard]] std::string ModuleBase(const std::string* name) const override { return std::format("ModuleBase({})", Text(name ? *name : std::string())); }

			[[nodiscard]] std::string SharedVariable(const Variable& variable) const override { return std::format("{} = {}", Place(variable), DefaultValue(variable.type)); }

			[[nodiscard]] std::string Constant(const Variable& variable, const std::string& value) const override { return std::format("{} = {}", Place(variable), value); }

			[[nodiscard]] std::string FunctionName(const std::string& name) const override { return "Script." + name; }

			[[nodiscard]] std::string Function(const std::string& name, const std::vector<Parameter>& parameters, const std::vector<Type>&, const std::string& body) const override
			{
				std::string signature;

				for (const auto& parameter : parameters)
					signature += (signature.empty() ? "" : ", ") + parameter.code;

				return std::format("\tfunction Script.{}({})\n{}\tend\n", name, signature, body);
			}

			[[nodiscard]] std::string Declared(const Variable& variable, const std::string& value) const override { return std::format("local {} = {}", variable.code, value); }

			[[nodiscard]] std::string DeclaredTogether(const std::vector<Variable>& variables, const std::string& values) const override { return std::format("local {} = {}", Names(variables), values); }

			[[nodiscard]] std::string Assigned(const Variable& variable, const std::string& value) const override { return std::format("{} = {}", Place(variable), value); }

			[[nodiscard]] std::string AssignedTogether(const std::vector<Variable>& variables, const std::string& values, size_t) const override { return std::format("{} = {}", Names(variables), values); }

			[[nodiscard]] std::string EntryAssigned(const std::string& table, const std::string& key, const std::string& value) const override { return std::format("{}:Set({}, {})", table, key, value); }

			[[nodiscard]] std::string EntryErased(const std::string& table, const std::string& key) const override { return std::format("{}:Erase({})", table, key); }

			[[nodiscard]] std::string Evaluated(const std::string& code) const override { return std::format("local _ = {}", code); }

			[[nodiscard]] std::string If(const std::string& indent, const std::string& condition) const override { return std::format("{}if {} then\n", indent, condition); }

			[[nodiscard]] std::string ElseIf(const std::string& indent, const std::string& condition) const override { return std::format("{}elseif {} then\n", indent, condition); }

			[[nodiscard]] std::string Else(const std::string& indent) const override { return indent + "else\n"; }

			[[nodiscard]] std::string While(const std::string& indent, const std::string& condition) const override { return std::format("{}while {} do\n", indent, condition); }

			[[nodiscard]] std::string For(const std::string& indent, const Loop& loop) const override
			{
				return std::format("{0}for {1}_number = Number({2}), Number({3}), {4} do\n{0}\tlocal {1} = Whole({1}_number)\n", indent, loop.variable, loop.start, loop.limit, loop.step);
			}

			[[nodiscard]] std::string Do(const std::string& indent) const override { return indent + "do\n"; }

			[[nodiscard]] std::string End(const std::string& indent) const override { return indent + "end\n"; }

			[[nodiscard]] std::string Break() const override { return "do break end"; }

			[[nodiscard]] std::string Return(const std::vector<std::string>& values) const override
			{
				if (values.empty())
					return "do return end";

				std::string joined;

				for (const auto& value : values)
					joined += (joined.empty() ? "" : ", ") + value;

				return std::format("do return {} end", joined);
			}

			[[nodiscard]] std::string ReturnDefault(const std::vector<Type>& types) const override
			{
				std::vector<std::string> values;

				for (const auto type : types)
					values.push_back(DefaultValue(type));

				return Return(values);
			}

			[[nodiscard]] std::string_view HelperFunctions() const override { return helperFunctions; }

		private:
			[[nodiscard]] std::string DefaultValue(const Type type) const
			{
				switch (type)
				{
				case Type::Integer: return "0ULL";
				case Type::Boolean: return "false";
				case Type::Text: return "\"\"";
				default: return Table(type, {});
				}
			}

			[[nodiscard]] std::string Names(const std::vector<Variable>& variables) const
			{
				std::string names;

				for (const auto& variable : variables)
					names += (names.empty() ? "" : ", ") + Place(variable);

				return names;
			}
		};
	}

	const Dialect& LuaDialect()
	{
		static const Lua dialect;

		return dialect;
	}
}
