#include "Core/Lua/DecryptionDialect.hpp"

#include <array>
#include <format>

namespace DecryptionTranslator
{
	namespace
	{
		constexpr std::array<std::string_view, 107> reservedNames{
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
			"Table",
			"TextTable",
			"BasicTable",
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
		};

		constexpr const char* helperFunctions = R"(
public class BasicTable<T>
{
    private readonly Dictionary<ulong, T> entries = [];
    private readonly T missing;

    protected BasicTable(T missing, T[] values)
    {
        this.missing = missing;

        for (var index = 0; index < values.Length; index++)
            entries[(ulong)index + 1] = values[index];
    }

    public T Get(ulong key) => entries.TryGetValue(key, out var value) ? value : missing;

    public bool Has(ulong key) => entries.ContainsKey(key);

    public ulong Length()
    {
        var length = (ulong)entries.Count;

        while (length > 0 && !Has(length))
            length--;

        return length;
    }

    public void Set(ulong key, T value) => entries[key] = value;

    public void Erase(ulong key) => entries.Remove(key);
}

public sealed class Table(params ulong[] values) : BasicTable<ulong>(0, values);

public sealed class TextTable(params byte[][] values) : BasicTable<byte[]>([], values);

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

    public static byte[] JoinText(TextTable parts, byte[] separator)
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
}
)";

		class CSharp final : public Dialect
		{
		public:
			[[nodiscard]] std::span<const std::string_view> ReservedNames() const override { return reservedNames; }

			[[nodiscard]] std::string TypeName(const Type type) const override
			{
				switch (type)
				{
				case Type::Integer: return "ulong";
				case Type::Boolean: return "bool";
				case Type::Text: return "byte[]";
				case Type::Table: return "Table";
				case Type::TextTable: return "TextTable";
				case Type::Nil: return "void";
				}

				return "void";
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

			[[nodiscard]] std::string Table(const Type type, const std::string& elements) const override { return std::format("new {}({})", TypeName(type), elements); }

			[[nodiscard]] std::string First(const std::string& values) const override { return values + ".Item1"; }

			[[nodiscard]] std::string TextLength(const std::string& text) const override { return std::format("(ulong){}.Length", text); }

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

			[[nodiscard]] std::string Chosen(Type, const std::string& condition, const std::string& whenTrue, const std::string& whenFalse) const override { return std::format("({} ? {} : {})", condition, whenTrue, whenFalse); }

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
				const bool isValue = variable.type == Type::Integer || variable.type == Type::Boolean;

				return std::format("private static {} {}{};", TypeName(variable.type), variable.code, isValue ? "" : variable.type == Type::Text ? " = []" : " = new()");
			}

			[[nodiscard]] std::string Constant(const Variable& variable, const std::string& value) const override { return std::format("private static readonly {} {} = {};", TypeName(variable.type), variable.code, value); }

			[[nodiscard]] std::string Function(const std::string& name, const std::vector<Parameter>& parameters, const std::vector<Type>& returns, const std::string& body) const override
			{
				std::string signature;

				for (const auto& parameter : parameters)
					signature += std::format("{}{} {}", signature.empty() ? "" : ", ", TypeName(parameter.type), parameter.code);

				std::string returnType;

				for (const auto type : returns)
					returnType += (returnType.empty() ? "" : ", ") + TypeName(type);

				if (returns.size() != 1)
					returnType = returns.empty() ? "void" : std::format("({})", returnType);

				return std::format("\tpublic static {} {}({})\n\t{{\n{}\t}}\n", returnType, name, signature, body);
			}

			[[nodiscard]] std::string Declared(const Variable& variable, const std::string& value) const override { return std::format("{} {} = {};", TypeName(variable.type), variable.code, value); }

			[[nodiscard]] std::string DeclaredTogether(const std::vector<Variable>& variables, const std::string& values) const override { return std::format("var ({}) = {};", Names(variables, variables.size()), values); }

			[[nodiscard]] std::string AssignedTogether(const std::vector<Variable>& variables, const std::string& values, const size_t valueCount) const override { return std::format("({}) = {};", Names(variables, valueCount), values); }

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

			[[nodiscard]] std::string Return(const std::vector<std::string>& values) const override
			{
				if (values.empty())
					return "return;";

				std::string joined;

				for (const auto& value : values)
					joined += (joined.empty() ? "" : ", ") + value;

				return values.size() == 1 ? std::format("return {};", joined) : std::format("return ({});", joined);
			}

			[[nodiscard]] std::string ReturnDefault(const std::vector<Type>& types) const override
			{
				std::vector<std::string> values;

				for (const auto type : types)
				{
					switch (type)
					{
					case Type::Integer: values.push_back("0UL"); break;
					case Type::Boolean: values.push_back("false"); break;
					case Type::Text: values.push_back(Text({})); break;
					default: values.push_back(Table(type, {})); break;
					}
				}

				return Return(values);
			}

			[[nodiscard]] std::string_view HelperFunctions() const override { return helperFunctions; }

		private:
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
