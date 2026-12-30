#include "Core/Lua/DecryptionDialect.hpp"

#include <format>

namespace DecryptionTranslator
{
	namespace
	{
		constexpr std::string_view reservedNames[]{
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
			"CreateKeyedTable",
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
			"PaddedText",
			"FormatInteger",
			"FormatText",
			"QuoteText",
			"ReadText",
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
    if type(key) == "string" then
        return "s" .. key
    end

    local number = tonumber(key)

    return number < 2 ^ 53 and number or tostring(key)
end

local function CreateTable(missing, ...)
    local values = { ... }
    local created = setmetatable({ entries = {}, keys = {}, count = #values, missing = missing }, BasicTable)

    for index, value in ipairs(values) do
        created.entries[index] = value
        created.keys[index] = Whole(index)
    end

    return created
end

local function CreateKeyedTable(missing, entries)
    local created = CreateTable(missing)

    for _, entry in ipairs(entries) do
        created:Set(entry[1], entry[2])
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
    local converted = tableKey(key)

    if self.entries[converted] == nil then
        self.count = self.count + 1
    end

    self.entries[converted] = value
    self.keys[converted] = key
end

function BasicTable:Erase(key)
    local converted = tableKey(key)

    if self.entries[converted] ~= nil then
        self.count = self.count - 1
        self.entries[converted] = nil
        self.keys[converted] = nil
    end
end

function BasicTable:Pairs()
    local snapshot = {}

    for converted, value in pairs(self.entries) do
        snapshot[#snapshot + 1] = { self.keys[converted], value }
    end

    local index = 0

    return function()
        index = index + 1

        local entry = snapshot[index]

        if entry then
            return entry[1], entry[2]
        end
    end
end

function BasicTable:Sequence()
    local key = 0

    return function()
        key = key + 1

        local value = self.entries[key]

        if value ~= nil then
            return Whole(key), value
        end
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

local function PaddedText(text, flags, width)
    width = tonumber(width)

    if #text >= width then
        return text
    end

    local padding = string.rep(" ", width - #text)

    return band(flags, 1) ~= 0 and text .. padding or padding .. text
end

local function FormatInteger(value, flags, width, precision, conversion)
    conversion = string.char(tonumber(conversion))

    if conversion == "c" then
        return PaddedText(string.char(tonumber(band(value, 0xFF))), flags, width)
    end

    local isSigned = conversion == "d" or conversion == "i"
    local isNegative = isSigned and Signed(value) < 0
    local base = conversion == "o" and 8ULL or (conversion == "x" or conversion == "X") and 16ULL or 10ULL
    local characters = conversion == "X" and "0123456789ABCDEF" or "0123456789abcdef"
    local magnitude = isNegative and 0ULL - value or value + 0ULL
    local digits = ""

    while magnitude ~= 0 do
        local digit = tonumber(magnitude % base)

        digits = characters:sub(digit + 1, digit + 1) .. digits
        magnitude = magnitude / base
    end

    if digits == "" and precision ~= 0 then
        digits = "0"
    end

    if precision ~= 0xFFFFFFFFFFFFFFFFULL and #digits < precision then
        digits = string.rep("0", tonumber(precision) - #digits) .. digits
    end

    if band(flags, 16) ~= 0 and base == 8 and digits:sub(1, 1) ~= "0" then
        digits = "0" .. digits
    end

    local prefix = isNegative and "-" or (isSigned and band(flags, 4) ~= 0) and "+" or (isSigned and band(flags, 8) ~= 0) and " " or ""

    if band(flags, 16) ~= 0 and base == 16 and value ~= 0 then
        prefix = prefix .. (conversion == "X" and "0X" or "0x")
    end

    local padsWithZeros = band(flags, 2) ~= 0 and band(flags, 1) == 0 and precision == 0xFFFFFFFFFFFFFFFFULL
    local length = #prefix + #digits

    if padsWithZeros and length < width then
        digits = string.rep("0", tonumber(width) - length) .. digits
    end

    return PaddedText(prefix .. digits, flags, width)
end

local function FormatText(text, flags, width, precision)
    if precision < #text then
        text = text:sub(1, tonumber(precision))
    end

    return PaddedText(text, flags, width)
end

local function QuoteText(text)
    local parts = { "\"" }

    for index = 1, #text do
        local byte = text:byte(index)
        local nextByte = text:byte(index + 1)
        local nextIsDigit = nextByte ~= nil and nextByte >= 48 and nextByte <= 57

        if byte == 34 or byte == 92 or byte == 10 then
            parts[#parts + 1] = "\\" .. string.char(byte)
        elseif byte < 32 or byte == 127 then
            parts[#parts + 1] = nextIsDigit and string.format("\\%03d", byte) or "\\" .. byte
        else
            parts[#parts + 1] = string.char(byte)
        end
    end

    parts[#parts + 1] = "\""

    return table.concat(parts)
end

local function ReadText(address, maximum, wide)
    local size = wide and 2 or 1
    local units = {}

    for index = 0, tonumber(maximum) - 1 do
        local bytes = Memory.readBytes(tonumber(address + index * size), size)
        local unit = bytes[0] + (wide and bytes[1] * 256 or 0)

        if unit == 0 then
            break
        end

        units[#units + 1] = unit
    end

    local characters = {}
    local index = 1

    while index <= #units do
        local codePoint = units[index]
        local nextUnit = units[index + 1]

        if wide and codePoint >= 0xD800 and codePoint <= 0xDBFF and nextUnit and nextUnit >= 0xDC00 and nextUnit <= 0xDFFF then
            codePoint = 0x10000 + (codePoint - 0xD800) * 0x400 + (nextUnit - 0xDC00)
            index = index + 1
        end

        if not wide or codePoint < 0x80 then
            characters[#characters + 1] = string.char(codePoint)
        elseif codePoint < 0x800 then
            characters[#characters + 1] = string.char(0xC0 + math.floor(codePoint / 0x40), 0x80 + codePoint % 0x40)
        elseif codePoint < 0x10000 then
            characters[#characters + 1] = string.char(0xE0 + math.floor(codePoint / 0x1000), 0x80 + math.floor(codePoint / 0x40) % 0x40, 0x80 + codePoint % 0x40)
        else
            characters[#characters + 1] = string.char(0xF0 + math.floor(codePoint / 0x40000), 0x80 + math.floor(codePoint / 0x1000) % 0x40, 0x80 + math.floor(codePoint / 0x40) % 0x40, 0x80 + codePoint % 0x40)
        end

        index = index + 1
    end

    return table.concat(characters)
end
)";

		class Lua final : public Dialect
		{
		public:
			[[nodiscard]] std::span<const std::string_view> ReservedNames() const override { return reservedNames; }

			[[nodiscard]] std::string TypeName(const ValueType&) const override { return {}; }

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

			[[nodiscard]] std::string Table(const ValueType& type, const std::string& elements) const override { return std::format("CreateTable({}{}{})", DefaultValue(type.Element()), elements.empty() ? "" : ", ", elements); }

			[[nodiscard]] std::string KeyedTable(const ValueType& type, const std::vector<std::pair<std::string, std::string>>& entries) const override
			{
				std::string pairs;

				for (const auto& [key, value] : entries)
					pairs += std::format("{}{{ {}, {} }}", pairs.empty() ? "" : ", ", key, value);

				return std::format("CreateKeyedTable({}, {{ {} }})", DefaultValue(type.Element()), pairs);
			}

			[[nodiscard]] std::string Record(const ValueType& type, const std::vector<std::string>& values) const override
			{
				std::string fields;

				for (size_t index = 0; index < values.size(); index++)
					fields += std::format("{}{} = {}", index ? ", " : "", type.fields[index], values[index]);

				return std::format("{{ {} }}", fields);
			}

			[[nodiscard]] std::string RecordDefinition(const ValueType&) const override { return {}; }

			[[nodiscard]] std::string Null(const ValueType&) const override { return "nil"; }

			[[nodiscard]] std::string Place(const Variable& variable) const override { return (variable.isShared || variable.isConstant ? "Script." : "") + variable.code; }

			[[nodiscard]] std::string Value(const Variable& variable) const override { return Place(variable); }

			[[nodiscard]] std::string Borrowed(const Variable& variable) const override { return Place(variable); }

			[[nodiscard]] std::string First(const std::string& values) const override { return std::format("({})", values); }

			[[nodiscard]] std::string Entry(const std::string& table, const std::string& key) const override { return std::format("{}:Get({})", table, key); }

			[[nodiscard]] std::string HasEntry(const std::string& table, const std::string& key) const override { return std::format("{}:Has({})", table, key); }

			[[nodiscard]] std::string TableLength(const std::string& table) const override { return table + ":Length()"; }

			[[nodiscard]] std::string TextLength(const std::string& text) const override { return std::format("Whole(#{})", text); }

			[[nodiscard]] std::string Field(const std::string& record, const std::string& field) const override { return std::format("{}.{}", record, field); }

			[[nodiscard]] std::string Present(const std::string& handle) const override { return std::format("({} ~= nil)", handle); }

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

			[[nodiscard]] std::string Chosen(const ValueType& type, const std::string& condition, const std::string& whenTrue, const std::string& whenFalse) const override
			{
				if (type.kind == Type::Boolean)
					return std::format("(({0} and {1}) or (not {0} and {2}))", condition, whenTrue, whenFalse);

				if (type.IsHandle())
					return std::format("(function() if {} then return {} end return {} end)()", condition, whenTrue, whenFalse);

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

			[[nodiscard]] std::string Function(const std::string& name, const std::vector<Parameter>& parameters, const std::vector<ValueType>&, const std::string& body) const override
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

			[[nodiscard]] std::string FieldAssigned(const std::string& record, const std::string& field, const std::string& value) const override { return std::format("{}.{} = {}", record, field, value); }

			[[nodiscard]] std::string Evaluated(const std::string& code) const override { return std::format("local _ = {}", code); }

			[[nodiscard]] std::string If(const std::string& indent, const std::string& condition) const override { return std::format("{}if {} then\n", indent, condition); }

			[[nodiscard]] std::string ElseIf(const std::string& indent, const std::string& condition) const override { return std::format("{}elseif {} then\n", indent, condition); }

			[[nodiscard]] std::string Else(const std::string& indent) const override { return indent + "else\n"; }

			[[nodiscard]] std::string While(const std::string& indent, const std::string& condition) const override { return std::format("{}while {} do\n", indent, condition); }

			[[nodiscard]] std::string For(const std::string& indent, const Loop& loop) const override
			{
				return std::format("{0}for {1}_number = Number({2}), Number({3}), {4} do\n{0}\tlocal {1} = Whole({1}_number)\n", indent, loop.variable, loop.start, loop.limit, loop.step);
			}

			[[nodiscard]] std::string ForEach(const std::string& indent, const Iteration& iteration) const override
			{
				return std::format("{}for {}, {} in {}:{}() do\n", indent, iteration.key, iteration.value, iteration.table, iteration.isOrdered ? "Sequence" : "Pairs");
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

			[[nodiscard]] std::string ReturnDefault(const std::vector<ValueType>& types) const override
			{
				std::vector<std::string> values;

				for (const auto& type : types)
					values.push_back(DefaultValue(type));

				return Return(values);
			}

			[[nodiscard]] std::string_view HelperFunctions() const override { return helperFunctions; }

		private:
			[[nodiscard]] std::string DefaultValue(const ValueType& type) const
			{
				switch (type.kind)
				{
				case Type::Boolean: return "false";
				case Type::Text: return "\"\"";
				case Type::Table:
				case Type::Record: return "nil";
				default: return "0ULL";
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
