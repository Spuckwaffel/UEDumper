#include "Core/Lua/DecryptionDialect.hpp"

#include <format>

namespace DecryptionTranslator
{
	namespace
	{
		constexpr std::string_view reservedNames[]{
			"abstract",
			"as",
			"base",
			"bool",
			"byte",
			"case",
			"catch",
			"char",
			"checked",
			"class",
			"const",
			"continue",
			"decimal",
			"default",
			"delegate",
			"do",
			"double",
			"else",
			"enum",
			"event",
			"explicit",
			"extern",
			"false",
			"finally",
			"fixed",
			"float",
			"for",
			"foreach",
			"goto",
			"if",
			"implicit",
			"in",
			"int",
			"interface",
			"internal",
			"is",
			"lock",
			"long",
			"namespace",
			"new",
			"null",
			"object",
			"operator",
			"out",
			"override",
			"params",
			"private",
			"protected",
			"public",
			"readonly",
			"ref",
			"return",
			"sbyte",
			"sealed",
			"short",
			"sizeof",
			"stackalloc",
			"static",
			"string",
			"struct",
			"switch",
			"this",
			"throw",
			"true",
			"try",
			"typeof",
			"uint",
			"ulong",
			"unchecked",
			"unsafe",
			"ushort",
			"using",
			"virtual",
			"void",
			"volatile",
			"while",
			"Script",
			"Decryption",
			"DecryptionHelpers",
			"Memory",
			"Layout",
			"BasicTable",
			"TextComparer",
			"InitializeScript",
			"Signed",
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
			"JoinTexts",
			"SameText",
			"TextByte",
			"TextPart",
			"TextCharacters",
			"JoinText",
			"PaddedText",
			"FormatInteger",
			"FormatText",
			"QuoteText",
			"ReadText",
		};

		constexpr const char* helperFunctions = R"(
public sealed class BasicTable<TKey, TValue> where TKey : notnull
{
    private readonly Dictionary<TKey, TValue> entries;
    private readonly TValue missing;

    private BasicTable(TValue missing)
    {
        this.missing = missing;
        entries = typeof(TKey) == typeof(byte[]) ? new Dictionary<TKey, TValue>((IEqualityComparer<TKey>)(object)TextComparer.Instance) : new Dictionary<TKey, TValue>();
    }

    public static BasicTable<TKey, TValue> FromValues(TValue missing, params TValue[] values)
    {
        var table = new BasicTable<TKey, TValue>(missing);

        for (var index = 0; index < values.Length; index++)
            table.entries[(TKey)(object)((ulong)index + 1)] = values[index];

        return table;
    }

    public static BasicTable<TKey, TValue> FromPairs(TValue missing, params (TKey Key, TValue Value)[] pairs)
    {
        var table = new BasicTable<TKey, TValue>(missing);

        foreach (var (key, value) in pairs)
            table.entries[key] = value;

        return table;
    }

    public TValue Get(TKey key) => entries.TryGetValue(key, out var value) ? value : missing;

    public bool Has(TKey key) => entries.ContainsKey(key);

    public ulong Length()
    {
        var length = (ulong)entries.Count;

        while (length > 0 && !Has((TKey)(object)length))
            length--;

        return length;
    }

    public void Set(TKey key, TValue value) => entries[key] = value;

    public void Erase(TKey key) => entries.Remove(key);

    public List<KeyValuePair<TKey, TValue>> Pairs() => [.. entries];

    public List<KeyValuePair<ulong, TValue>> Sequence()
    {
        var sequence = new List<KeyValuePair<ulong, TValue>>();

        for (ulong key = 1; Has((TKey)(object)key); key++)
            sequence.Add(new(key, Get((TKey)(object)key)));

        return sequence;
    }
}

internal sealed class TextComparer : IEqualityComparer<byte[]>
{
    public static readonly TextComparer Instance = new();

    public bool Equals(byte[]? left, byte[]? right) => left.AsSpan().SequenceEqual(right);

    public int GetHashCode(byte[] text)
    {
        var hash = new HashCode();
        hash.AddBytes(text);

        return hash.ToHashCode();
    }
}

internal static class DecryptionHelpers
{
    public static long Signed(ulong value) => unchecked((long)value);

    private static ulong Mask(int bits) => ulong.MaxValue >> (64 - bits);

    public static ulong RotateLeft(int bits, ulong value, ulong count)
    {
        value &= Mask(bits);
        var shift = (int)(count % (ulong)bits);

        return shift == 0 ? value : (value << shift | value >> (bits - shift)) & Mask(bits);
    }

    public static ulong RotateRight(int bits, ulong value, ulong count) => RotateLeft(bits, value, (ulong)bits - count % (ulong)bits);

    public static ulong ByteSwap(int bits, ulong value) => System.Buffers.Binary.BinaryPrimitives.ReverseEndianness(value) >> (64 - bits);

    public static ulong CarrylessMultiply(ulong left, ulong right)
    {
        ulong product = 0;

        for (var bit = 0; bit < 64; bit++)
        {
            if ((right >> bit & 1) != 0)
                product ^= left << bit;
        }

        return product;
    }

    public static ulong CarrylessMultiplyHigh(ulong left, ulong right)
    {
        ulong product = 0;

        for (var bit = 1; bit < 64; bit++)
        {
            if ((right >> bit & 1) != 0)
                product ^= left >> (64 - bit);
        }

        return product;
    }

    public static ulong ShiftLeft(ulong value, ulong count) => Signed(count) switch
    {
        >= 0 and < 64 => value << (int)count,
        < 0 and > -64 => value >> (int)-Signed(count),
        _ => 0,
    };

    public static ulong ShiftRight(ulong value, ulong count) => ShiftLeft(value, unchecked(0 - count));

    public static ulong FloorModulo(ulong left, ulong right)
    {
        if (right == 0 || Signed(right) == -1)
            return 0;

        var remainder = Signed(left) % Signed(right);

        if (remainder != 0 && remainder < 0 != Signed(right) < 0)
            remainder += Signed(right);

        return unchecked((ulong)remainder);
    }

    public static ulong FloorDivide(ulong left, ulong right)
    {
        if (right == 0)
            return 0;

        if (Signed(right) == -1)
            return unchecked(0 - left);

        var quotient = Signed(left) / Signed(right);

        if (Signed(left) % Signed(right) != 0 && Signed(left) < 0 != Signed(right) < 0)
            quotient--;

        return unchecked((ulong)quotient);
    }

    public static ulong MinimumInteger(ulong left, ulong right) => Signed(left) < Signed(right) ? left : right;

    public static ulong MaximumInteger(ulong left, ulong right) => Signed(left) > Signed(right) ? left : right;

    public static byte[] IntegerText(ulong value) => System.Text.Encoding.ASCII.GetBytes(Signed(value).ToString(System.Globalization.CultureInfo.InvariantCulture));

    public static byte[] JoinTexts(byte[] left, byte[] right) => [.. left, .. right];

    public static bool SameText(byte[] left, byte[] right) => left.AsSpan().SequenceEqual(right);

    private static ulong TextPosition(byte[] text, ulong position) => Signed(position) < 0 ? unchecked(position + (ulong)text.Length + 1) : position;

    public static ulong TextByte(byte[] text, ulong position)
    {
        var index = unchecked(TextPosition(text, position) - 1);

        return index < (ulong)text.Length ? text[index] : 0ul;
    }

    public static byte[] TextPart(byte[] text, ulong first, ulong last)
    {
        var begin = Math.Max(Signed(TextPosition(text, first)), 1);
        var end = Math.Min(Signed(TextPosition(text, last)), text.Length);

        return begin > end ? [] : text[(int)(begin - 1)..(int)end];
    }

    public static byte[] TextCharacters(params ulong[] characters) => Array.ConvertAll(characters, character => unchecked((byte)character));

    public static byte[] JoinText(BasicTable<ulong, byte[]> parts, byte[] separator)
    {
        var text = new List<byte>();

        for (ulong index = 1; index <= parts.Length(); index++)
        {
            if (index > 1)
                text.AddRange(separator);

            text.AddRange(parts.Get(index));
        }

        return [.. text];
    }

    private static byte[] PaddedText(byte[] text, ulong flags, ulong width)
    {
        if ((ulong)text.Length >= width)
            return text;

        var padding = new byte[(int)(width - (ulong)text.Length)];
        Array.Fill(padding, (byte)' ');

        return (flags & 1) != 0 ? [.. text, .. padding] : [.. padding, .. text];
    }

    public static byte[] FormatInteger(ulong value, ulong flags, ulong width, ulong precision, ulong conversion)
    {
        if (conversion == 'c')
            return PaddedText([unchecked((byte)value)], flags, width);

        var isSigned = conversion == 'd' || conversion == 'i';
        var isNegative = isSigned && Signed(value) < 0;
        var numberBase = conversion == 'o' ? 8UL : conversion == 'x' || conversion == 'X' ? 16UL : 10UL;
        var digitCharacters = conversion == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
        var digits = "";

        for (var magnitude = isNegative ? unchecked(0 - value) : value; magnitude != 0; magnitude /= numberBase)
            digits = digitCharacters[(int)(magnitude % numberBase)] + digits;

        if (digits.Length == 0 && precision != 0)
            digits = "0";

        if (precision != ulong.MaxValue && (ulong)digits.Length < precision)
            digits = new string('0', (int)(precision - (ulong)digits.Length)) + digits;

        if ((flags & 16) != 0 && numberBase == 8 && !digits.StartsWith('0'))
            digits = "0" + digits;

        var prefix = isNegative ? "-" : isSigned && (flags & 4) != 0 ? "+" : isSigned && (flags & 8) != 0 ? " " : "";

        if ((flags & 16) != 0 && numberBase == 16 && value != 0)
            prefix += conversion == 'X' ? "0X" : "0x";

        var padsWithZeros = (flags & 2) != 0 && (flags & 1) == 0 && precision == ulong.MaxValue;

        if (padsWithZeros && (ulong)(prefix.Length + digits.Length) < width)
            digits = new string('0', (int)(width - (ulong)(prefix.Length + digits.Length))) + digits;

        return PaddedText(System.Text.Encoding.ASCII.GetBytes(prefix + digits), flags, width);
    }

    public static byte[] FormatText(byte[] text, ulong flags, ulong width, ulong precision) => PaddedText(precision < (ulong)text.Length ? text[..(int)precision] : text, flags, width);

    public static byte[] QuoteText(byte[] text)
    {
        var quoted = new List<byte> { (byte)'"' };

        for (var index = 0; index < text.Length; index++)
        {
            var character = text[index];
            var nextIsDigit = index + 1 < text.Length && text[index + 1] >= '0' && text[index + 1] <= '9';

            if (character == '"' || character == '\\' || character == '\n')
            {
                quoted.Add((byte)'\\');
                quoted.Add(character);
            }
            else if (character < 0x20 || character == 0x7F)
            {
                quoted.Add((byte)'\\');
                quoted.AddRange(System.Text.Encoding.ASCII.GetBytes(nextIsDigit ? character.ToString("D3") : character.ToString()));
            }
            else
            {
                quoted.Add(character);
            }
        }

        quoted.Add((byte)'"');

        return [.. quoted];
    }

    public static byte[] ReadText(ulong address, ulong maximum, bool wide)
    {
        var size = wide ? 2 : 1;
        var units = new List<char>();
        Span<byte> unit = stackalloc byte[2];

        for (ulong index = 0; index < maximum; index++)
        {
            unit.Clear();
            Memory.Read(unchecked(address + index * (ulong)size), unit[..size]);

            var character = (char)(unit[0] | unit[1] << 8);

            if (character == 0)
                break;

            units.Add(character);
        }

        return wide ? System.Text.Encoding.UTF8.GetBytes(units.ToArray()) : units.ConvertAll(character => (byte)character).ToArray();
    }
}
)";

		class CSharp final : public Dialect
		{
		public:
			[[nodiscard]] std::span<const std::string_view> ReservedNames() const override { return reservedNames; }

			[[nodiscard]] std::string TypeName(const ValueType& type) const override
			{
				switch (type.kind)
				{
				case Type::Boolean: return "bool";
				case Type::Text: return "byte[]";
				case Type::Table: return std::format("BasicTable<{}, {}>", TypeName(type.Key()), TypeName(type.Element()));
				case Type::Record: return RecordName(type);
				case Type::Nil: return "void";
				default: return "ulong";
				}
			}

			[[nodiscard]] std::string Integer(const std::string& text) const override { return text + "UL"; }

			[[nodiscard]] std::string AllBits() const override { return "ulong.MaxValue"; }

			[[nodiscard]] std::string Text(const std::string& text) const override
			{
				std::string bytes;

				for (const auto character : text)
					bytes += std::format("{}0x{:02X}", bytes.empty() ? "" : ", ", static_cast<unsigned char>(character));

				return bytes.empty() ? "Array.Empty<byte>()" : std::format("new byte[] {{ {} }}", bytes);
			}

			[[nodiscard]] std::string Table(const ValueType& type, const std::string& elements) const override
			{
				return std::format("{}.FromValues({}{}{})", TypeName(type), DefaultValue(type.Element()), elements.empty() ? "" : ", ", elements);
			}

			[[nodiscard]] std::string KeyedTable(const ValueType& type, const std::vector<std::pair<std::string, std::string>>& entries) const override
			{
				std::string pairs;

				for (const auto& [key, value] : entries)
					pairs += std::format(", ({}, {})", key, value);

				return std::format("{}.FromPairs({}{})", TypeName(type), DefaultValue(type.Element()), pairs);
			}

			[[nodiscard]] std::string Record(const ValueType& type, const std::vector<std::string>& values) const override
			{
				std::string fields;

				for (size_t index = 0; index < values.size(); index++)
					fields += std::format("{}{} = {}", index ? ", " : "", type.fields[index], values[index]);

				return std::format("new {} {{ {} }}", RecordName(type), fields);
			}

			[[nodiscard]] std::string RecordDefinition(const ValueType& type) const override
			{
				std::string fields;

				for (size_t index = 0; index < type.fields.size(); index++)
					fields += std::format("\t\tpublic {} {} = {};\n", TypeName(type.parts[index]), type.fields[index], DefaultValue(type.parts[index]));

				return std::format("\tpublic sealed class {}\n\t{{\n{}\t}}\n", RecordName(type), fields);
			}

			[[nodiscard]] std::string Null(const ValueType&) const override { return "null!"; }

			[[nodiscard]] std::string First(const std::string& values) const override { return values + ".Item1"; }

			[[nodiscard]] std::string TextLength(const std::string& text) const override { return std::format("(ulong){}.Length", text); }

			[[nodiscard]] std::string Field(const std::string& record, const std::string& field) const override { return std::format("{}.{}", record, field); }

			[[nodiscard]] std::string Present(const std::string& handle) const override { return std::format("({} != null)", handle); }

			[[nodiscard]] std::string Negated(const std::string& value, bool) const override { return std::format("unchecked(0UL - {})", value); }

			[[nodiscard]] std::string Arithmetic(const char operation, const std::string& left, const std::string& right, const bool isConstant) const override
			{
				const bool canOverflow = operation == '+' || operation == '-' || operation == '*';

				return std::format("{}({} {} {})", isConstant && canOverflow ? "unchecked" : "", left, operation, right);
			}

			[[nodiscard]] std::string Shifted(const std::string& value, const std::string& operation, const int64_t count) const override { return std::format("({} {} {})", value, operation, count); }

			[[nodiscard]] std::string Equal(const Type type, const std::string& left, const std::string& right, const bool isEqual) const override
			{
				if (type == Type::Text)
					return std::format("{}SameText({}, {})", isEqual ? "" : "!", left, right);

				return std::format("({} {} {})", left, isEqual ? "==" : "!=", right);
			}

			[[nodiscard]] std::string Compared(const std::string& operation, const std::string& left, const std::string& right) const override { return std::format("(Signed({}) {} Signed({}))", left, operation, right); }

			[[nodiscard]] std::string Logical(const bool isAnd, const std::string& left, const std::string& right) const override { return std::format("({} {} {})", left, isAnd ? "&&" : "||", right); }

			[[nodiscard]] std::string Chosen(const ValueType&, const std::string& condition, const std::string& whenTrue, const std::string& whenFalse) const override { return std::format("({} ? {} : {})", condition, whenTrue, whenFalse); }

			[[nodiscard]] std::string IntegerText(const std::string& value) const override { return std::format("IntegerText({})", value); }

			[[nodiscard]] std::string Joined(const std::string& left, const std::string& right) const override { return std::format("JoinTexts({}, {})", left, right); }

			[[nodiscard]] std::string SizedHelper(const std::string_view name, const std::string& bits, const std::string& arguments) const override { return std::format("{}({}, {})", name, bits, arguments); }

			[[nodiscard]] std::string Characters(const std::string& characters) const override { return std::format("TextCharacters({})", characters); }

			[[nodiscard]] std::string Read(const std::string& bits, const bool isSigned, const std::string& address) const override { return std::format("{}({}, {})", isSigned ? "ReadSigned" : "ReadUnsigned", bits, address); }

			[[nodiscard]] std::string ModuleBase(const std::string* name) const override
			{
				std::string escaped;

				for (const char character : name ? *name : std::string())
					escaped += character == '"' || character == '\\' ? std::string("\\") + character : std::string(1, character);

				return std::format("ModuleBase(\"{}\")", escaped);
			}

			[[nodiscard]] std::string SharedVariable(const Variable& variable) const override
			{
				const bool isValue = variable.type.IsCopyable();

				return std::format("private static {} {}{};", TypeName(variable.type), variable.code, isValue ? "" : " = " + DefaultValue(variable.type));
			}

			[[nodiscard]] std::string Constant(const Variable& variable, const std::string& value) const override { return std::format("private static readonly {} {} = {};", TypeName(variable.type), variable.code, value); }

			[[nodiscard]] std::string Function(const std::string& name, const std::vector<Parameter>& parameters, const std::vector<ValueType>& returns, const std::string& body) const override
			{
				std::string signature;

				for (const auto& parameter : parameters)
					signature += std::format("{}{} {}", signature.empty() ? "" : ", ", TypeName(parameter.type), parameter.code);

				std::string returnType;

				for (const auto& type : returns)
					returnType += (returnType.empty() ? "" : ", ") + TypeName(type);

				if (returns.size() != 1)
					returnType = returns.empty() ? "void" : std::format("({})", returnType);

				return std::format("\tpublic static {} {}({})\n\t{{\n{}\t}}\n", returnType, name, signature, body);
			}

			[[nodiscard]] std::string Declared(const Variable& variable, const std::string& value) const override { return std::format("{} {} = {};", TypeName(variable.type), variable.code, value); }

			[[nodiscard]] std::string DeclaredTogether(const std::vector<Variable>& variables, const std::string& values) const override { return std::format("var ({}) = {};", Names(variables, variables.size()), values); }

			[[nodiscard]] std::string AssignedTogether(const std::vector<Variable>& variables, const std::string& values, const size_t valueCount) const override { return std::format("({}) = {};", Names(variables, valueCount), values); }

			[[nodiscard]] std::string FieldAssigned(const std::string& record, const std::string& field, const std::string& value) const override { return std::format("{}.{} = {};", record, field, value); }

			[[nodiscard]] std::string Evaluated(const std::string& code) const override { return std::format("{};", code); }

			[[nodiscard]] std::string If(const std::string& indent, const std::string& condition) const override { return std::format("{0}if ({1})\n{0}{{\n", indent, condition); }

			[[nodiscard]] std::string ElseIf(const std::string& indent, const std::string& condition) const override { return std::format("{0}}}\n{0}else if ({1})\n{0}{{\n", indent, condition); }

			[[nodiscard]] std::string Else(const std::string& indent) const override { return std::format("{0}}}\n{0}else\n{0}{{\n", indent); }

			[[nodiscard]] std::string While(const std::string& indent, const std::string& condition) const override { return std::format("{0}while ({1})\n{0}{{\n", indent, condition); }

			[[nodiscard]] std::string For(const std::string& indent, const Loop& loop) const override
			{
				const auto& variable = loop.variable;
				const auto advance = loop.step == 1 ? variable + "++" : loop.step > 0 ? std::format("{} += {}", variable, loop.step) : std::format("{} -= {}", variable, -loop.step);

				if (loop.isUnsigned)
					return std::format("{0}for (ulong {1} = {2}; {1} <= {3}; {4})\n{0}{{\n", indent, variable, loop.start, loop.limit, advance);

				return std::format("{0}for (ulong {1} = {2}, {3} = {4}; Signed({1}) {5} Signed({3}); {6})\n{0}{{\n", indent, variable, loop.start, loop.limitName, loop.limit, loop.step > 0 ? "<=" : ">=", advance);
			}

			[[nodiscard]] std::string ForEach(const std::string& indent, const Iteration& iteration) const override
			{
				return std::format(
					"{0}foreach (var {1}Entry in {3}.{4}())\n{0}{{\n{0}\tvar {1} = {1}Entry.Key;\n{0}\tvar {2} = {1}Entry.Value;\n", indent, iteration.key, iteration.value, iteration.table, iteration.isOrdered ? "Sequence" : "Pairs");
			}

			[[nodiscard]] std::string Return(const std::vector<std::string>& values) const override
			{
				if (values.empty())
					return "return;";

				std::string joined;

				for (const auto& value : values)
					joined += (joined.empty() ? "" : ", ") + value;

				return values.size() == 1 ? std::format("return {};", joined) : std::format("return ({});", joined);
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
				case Type::Text: return Text({});
				case Type::Table:
				case Type::Record: return Null(type);
				default: return "0UL";
				}
			}

			[[nodiscard]] static std::string Names(const std::vector<Variable>& variables, const size_t count)
			{
				std::string names;

				for (size_t index = 0; index < count; index++)
					names += (index ? ", " : "") + (index < variables.size() ? variables[index].code : std::string("_"));

				return names;
			}
		};
	}

	const Dialect& CSharpDialect()
	{
		static const CSharp dialect;

		return dialect;
	}
}
