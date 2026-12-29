#include "Core/Lua/DecryptionDialect.hpp"

#include <array>
#include <format>

namespace DecryptionTranslator
{
	namespace
	{
		constexpr std::array<std::string_view, 115> reservedNames{
			"alignas",
			"alignof",
			"and",
			"and_eq",
			"asm",
			"auto",
			"bitand",
			"bitor",
			"bool",
			"break",
			"case",
			"catch",
			"char",
			"char8_t",
			"char16_t",
			"char32_t",
			"class",
			"compl",
			"concept",
			"const",
			"consteval",
			"constexpr",
			"constinit",
			"const_cast",
			"continue",
			"co_await",
			"co_return",
			"co_yield",
			"decltype",
			"default",
			"delete",
			"do",
			"double",
			"dynamic_cast",
			"else",
			"enum",
			"explicit",
			"export",
			"extern",
			"false",
			"float",
			"for",
			"friend",
			"goto",
			"if",
			"inline",
			"int",
			"long",
			"mutable",
			"namespace",
			"new",
			"noexcept",
			"not",
			"not_eq",
			"nullptr",
			"operator",
			"or",
			"or_eq",
			"private",
			"protected",
			"public",
			"register",
			"reinterpret_cast",
			"requires",
			"return",
			"short",
			"signed",
			"sizeof",
			"static",
			"static_assert",
			"static_cast",
			"struct",
			"switch",
			"template",
			"this",
			"thread_local",
			"throw",
			"true",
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
			"wchar_t",
			"while",
			"xor",
			"xor_eq",
			"std",
			"Memory",
			"Table",
			"TextTable",
			"Initialize",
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
			"ReadSigned",
			"TextByte",
			"TextPart",
			"TextCharacters",
			"JoinText",
		};

		constexpr const char* helperFunctions = R"(
	constexpr int64_t Signed(const uint64_t value)
	{
		return static_cast<int64_t>(value);
	}

	template <typename T>
	constexpr uint64_t RotateLeft(const uint64_t value, const uint64_t count)
	{
		return std::rotl(static_cast<T>(value), static_cast<int>(count % (sizeof(T) * 8)));
	}

	template <typename T>
	constexpr uint64_t RotateRight(const uint64_t value, const uint64_t count)
	{
		return std::rotr(static_cast<T>(value), static_cast<int>(count % (sizeof(T) * 8)));
	}

	template <typename T>
	constexpr uint64_t ByteSwap(const uint64_t value)
	{
		uint64_t swapped = 0;

		for (size_t byte = 0; byte < sizeof(T); byte++)
			swapped |= ((value >> (byte * 8)) & 0xFF) << ((sizeof(T) - 1 - byte) * 8);

		return swapped;
	}

	constexpr uint64_t CarrylessMultiply(const uint64_t left, const uint64_t right)
	{
		uint64_t product = 0;

		for (int bit = 0; bit < 64; bit++)
		{
			if ((right >> bit) & 1)
				product ^= left << bit;
		}

		return product;
	}

	constexpr uint64_t CarrylessMultiplyHigh(const uint64_t left, const uint64_t right)
	{
		uint64_t product = 0;

		for (int bit = 1; bit < 64; bit++)
		{
			if ((right >> bit) & 1)
				product ^= left >> (64 - bit);
		}

		return product;
	}

	constexpr uint64_t ShiftLeft(const uint64_t value, const uint64_t count)
	{
		const int64_t signedCount = Signed(count);

		if (signedCount <= -64 || signedCount >= 64)
			return 0;

		return signedCount >= 0 ? value << signedCount : value >> -signedCount;
	}

	constexpr uint64_t ShiftRight(const uint64_t value, const uint64_t count)
	{
		return ShiftLeft(value, 0 - count);
	}

	constexpr uint64_t FloorDivide(const uint64_t left, const uint64_t right)
	{
		const int64_t dividend = Signed(left);
		const int64_t divisor = Signed(right);

		if (divisor == 0)
			return 0;

		if (divisor == -1)
			return 0 - left;

		int64_t quotient = dividend / divisor;

		if (dividend % divisor != 0 && (dividend < 0) != (divisor < 0))
			quotient--;

		return static_cast<uint64_t>(quotient);
	}

	constexpr uint64_t FloorModulo(const uint64_t left, const uint64_t right)
	{
		const int64_t dividend = Signed(left);
		const int64_t divisor = Signed(right);

		if (divisor == 0 || divisor == -1)
			return 0;

		int64_t remainder = dividend % divisor;

		if (remainder != 0 && (remainder < 0) != (divisor < 0))
			remainder += divisor;

		return static_cast<uint64_t>(remainder);
	}

	constexpr uint64_t MinimumInteger(const uint64_t left, const uint64_t right)
	{
		return Signed(left) < Signed(right) ? left : right;
	}

	constexpr uint64_t MaximumInteger(const uint64_t left, const uint64_t right)
	{
		return Signed(left) > Signed(right) ? left : right;
	}

	template <typename T>
	uint64_t ReadSigned(const uint64_t address)
	{
		return static_cast<uint64_t>(static_cast<int64_t>(Memory::Read<T>(address)));
	}

	template <typename Element>
	class BasicTable
	{
	public:
		BasicTable() = default;

		BasicTable(const std::initializer_list<Element> values)
		{
			uint64_t key = 1;

			for (const auto& value : values)
				entries[key++] = value;
		}

		[[nodiscard]] Element Get(const uint64_t key) const
		{
			const auto found = entries.find(key);

			return found == entries.end() ? Element{} : found->second;
		}

		[[nodiscard]] bool Has(const uint64_t key) const { return entries.contains(key); }

		[[nodiscard]] uint64_t Length() const
		{
			uint64_t length = entries.size();

			while (length > 0 && !Has(length))
				length--;

			return length;
		}

		void Set(const uint64_t key, Element value) { entries[key] = std::move(value); }

		void Erase(const uint64_t key) { entries.erase(key); }

	private:
		std::unordered_map<uint64_t, Element> entries;
	};

	using Table = BasicTable<uint64_t>;

	using TextTable = BasicTable<std::string>;

	inline uint64_t TextPosition(const std::string& text, const uint64_t position)
	{
		return Signed(position) < 0 ? position + text.size() + 1 : position;
	}

	inline uint64_t TextByte(const std::string& text, const uint64_t position)
	{
		const uint64_t index = TextPosition(text, position) - 1;

		return index < text.size() ? static_cast<uint8_t>(text[index]) : 0;
	}

	inline std::string TextPart(const std::string& text, const uint64_t first, const uint64_t last)
	{
		const int64_t begin = std::max<int64_t>(Signed(TextPosition(text, first)), 1);
		const int64_t end = std::min<int64_t>(Signed(TextPosition(text, last)), static_cast<int64_t>(text.size()));

		return begin > end ? std::string() : text.substr(static_cast<size_t>(begin - 1), static_cast<size_t>(end - begin + 1));
	}

	inline std::string TextCharacters(const std::initializer_list<uint64_t> characters)
	{
		std::string text;

		for (const auto character : characters)
			text += static_cast<char>(character);

		return text;
	}

	inline std::string JoinText(const TextTable& parts, const std::string& separator)
	{
		const uint64_t length = parts.Length();
		std::string text;

		for (uint64_t index = 1; index <= length; index++)
			text += (index > 1 ? separator : std::string()) + parts.Get(index);

		return text;
	}
)";

		class Cpp final : public Dialect
		{
		public:
			[[nodiscard]] std::span<const std::string_view> ReservedNames() const override { return reservedNames; }

			[[nodiscard]] bool HasPlainLiterals() const override { return true; }

			[[nodiscard]] std::string TypeName(const Type type) const override
			{
				switch (type)
				{
				case Type::Integer: return "uint64_t";
				case Type::Boolean: return "bool";
				case Type::Text: return "std::string";
				case Type::Table: return "Table";
				case Type::TextTable: return "TextTable";
				case Type::Nil: return "void";
				}

				return "void";
			}

			[[nodiscard]] std::string Integer(const std::string& text) const override { return text + "ull"; }

			[[nodiscard]] std::string Zero() const override { return "0"; }

			[[nodiscard]] std::string AllBits() const override { return "~0ull"; }

			[[nodiscard]] std::string Text(const std::string& text) const override
			{
				if (text.empty())
					return "std::string()";

				std::string escaped;

				for (const auto character : text)
				{
					const auto byte = static_cast<unsigned char>(character);
					const bool isPlain = byte >= 0x20 && byte < 0x7F && character != '"' && character != '\\' && character != '?';

					escaped += isPlain ? std::string(1, character) : std::format("\\{:03o}", byte);
				}

				return std::format("std::string(\"{}\", {})", escaped, text.size());
			}

			[[nodiscard]] std::string Table(const Type type, const std::string& elements) const override { return std::format("{}{{{}}}", TypeName(type), elements); }

			[[nodiscard]] std::string First(const std::string& values) const override { return std::format("std::get<0>({})", values); }

			[[nodiscard]] std::string TextLength(const std::string& text) const override { return std::format("static_cast<uint64_t>({}.size())", text); }

			[[nodiscard]] std::string Negated(const std::string& value, bool) const override { return std::format("(0 - {})", value); }

			[[nodiscard]] std::string Arithmetic(const char operation, const std::string& left, const std::string& right, bool) const override { return std::format("({} {} {})", left, operation, right); }

			[[nodiscard]] std::string Shifted(const std::string& value, const std::string& operation, const int64_t count) const override { return std::format("({} {} {})", value, operation, count); }

			[[nodiscard]] std::string Equal(Type, const std::string& left, const std::string& right, const bool isEqual) const override { return std::format("({} {} {})", left, isEqual ? "==" : "!=", right); }

			[[nodiscard]] std::string Compared(const std::string& operation, const std::string& left, const std::string& right) const override { return std::format("(Signed({}) {} Signed({}))", left, operation, right); }

			[[nodiscard]] std::string Logical(const bool isAnd, const std::string& left, const std::string& right) const override { return std::format("({} {} {})", left, isAnd ? "&&" : "||", right); }

			[[nodiscard]] std::string Chosen(Type, const std::string& condition, const std::string& whenTrue, const std::string& whenFalse) const override { return std::format("({} ? {} : {})", condition, whenTrue, whenFalse); }

			[[nodiscard]] std::string IntegerText(const std::string& value) const override { return std::format("std::to_string(Signed({}))", value); }

			[[nodiscard]] std::string Joined(const std::string& left, const std::string& right) const override { return std::format("({} + {})", left, right); }

			[[nodiscard]] std::string SizedHelper(const std::string_view name, const std::string& bits, const std::string& arguments) const override { return std::format("{}<uint{}_t>({})", name, bits, arguments); }

			[[nodiscard]] std::string Characters(const std::string& characters) const override { return std::format("TextCharacters({{{}}})", characters); }

			[[nodiscard]] std::string Read(const std::string& bits, const bool isSigned, const std::string& address) const override
			{
				if (isSigned)
					return std::format("ReadSigned<int{}_t>({})", bits, address);

				if (bits == "64")
					return std::format("Memory::Read<uint64_t>({})", address);

				return std::format("static_cast<uint64_t>(Memory::Read<uint{}_t>({}))", bits, address);
			}

			[[nodiscard]] std::string ModuleBase(const std::string* name) const override
			{
				if (!name)
					return "Memory::BaseAddress()";

				std::string escaped;

				for (const char character : *name)
					escaped += character == '"' || character == '\\' ? std::string("\\") + character : std::string(1, character);

				return std::format("Memory::ModuleBaseAddress(\"{}\")", escaped);
			}

			[[nodiscard]] std::string SharedVariable(const Variable& variable) const override { return std::format("inline {} {}{{}};", TypeName(variable.type), variable.code); }

			[[nodiscard]] std::string SharedInteger(const Variable& variable) const override { return std::format("inline uint64_t {} = 0;", variable.code); }

			[[nodiscard]] std::string Constant(const Variable& variable, const std::string& value) const override { return std::format("inline constexpr {} {} = {};", TypeName(variable.type), variable.code, value); }

			[[nodiscard]] std::string Function(const std::string& name, const std::vector<Parameter>& parameters, const std::vector<Type>& returns, const std::string& body) const override
			{
				std::string signature;

				for (const auto& parameter : parameters)
					signature += std::format("{}{}{} {}", signature.empty() ? "" : ", ", parameter.isUsed ? "" : "[[maybe_unused]] ", TypeName(parameter.type), parameter.code);

				return std::format("\tinline {} {}({})\n\t{{\n{}\t}}\n", ReturnTypeName(returns), name, signature, body);
			}

			[[nodiscard]] std::string Declared(const Variable& variable, const std::string& value) const override { return std::format("{} {} = {};", TypeName(variable.type), variable.code, value); }

			[[nodiscard]] std::string DeclaredInput(const Variable& variable, const std::string& value) const override { return "const " + Declared(variable, value); }

			[[nodiscard]] std::string DeclaredTogether(const std::vector<Variable>& variables, const std::string& values) const override { return std::format("[[maybe_unused]] auto [{}] = {};", Names(variables), values); }

			[[nodiscard]] std::string AssignedTogether(const std::vector<Variable>& variables, const std::string& values, size_t) const override { return std::format("std::tie({}) = {};", Names(variables), values); }

			[[nodiscard]] std::string If(const std::string& indent, const std::string& condition) const override { return std::format("{0}if ({1})\n{0}{{\n", indent, condition); }

			[[nodiscard]] std::string ElseIf(const std::string& indent, const std::string& condition) const override { return std::format("{0}}}\n{0}else if ({1})\n{0}{{\n", indent, condition); }

			[[nodiscard]] std::string Else(const std::string& indent) const override { return std::format("{0}}}\n{0}else\n{0}{{\n", indent); }

			[[nodiscard]] std::string While(const std::string& indent, const std::string& condition) const override { return std::format("{0}while ({1})\n{0}{{\n", indent, condition); }

			[[nodiscard]] std::string For(const std::string& indent, const Loop& loop) const override
			{
				const auto& variable = loop.variable;
				const auto advance = loop.step == 1 ? variable + "++" : loop.step > 0 ? std::format("{} += {}", variable, loop.step) : std::format("{} -= {}", variable, -loop.step);

				if (loop.isUnsigned)
					return std::format("{0}for (uint64_t {1} = {2}; {1} <= {3}; {4})\n{0}{{\n", indent, variable, loop.start, loop.limit, advance);

				return std::format("{0}for (uint64_t {1} = {2}, {3} = {4}; Signed({1}) {5} Signed({3}); {6})\n{0}{{\n", indent, variable, loop.start, loop.limitName, loop.limit, loop.step > 0 ? "<=" : ">=", advance);
			}

			[[nodiscard]] std::string Return(const std::vector<std::string>& values) const override
			{
				if (values.empty())
					return "return;";

				if (values.size() == 1)
					return std::format("return {};", values.front());

				std::string joined;

				for (const auto& value : values)
					joined += (joined.empty() ? "" : ", ") + value;

				return std::format("return {{ {} }};", joined);
			}

			[[nodiscard]] std::string ReturnDefault(const std::vector<Type>&) const override { return "return {};"; }

			[[nodiscard]] std::string_view HelperFunctions() const override { return helperFunctions; }

		private:
			[[nodiscard]] std::string ReturnTypeName(const std::vector<Type>& types) const
			{
				if (types.empty())
					return "void";

				if (types.size() == 1)
					return TypeName(types.front());

				std::string name;

				for (const auto type : types)
					name += (name.empty() ? "" : ", ") + TypeName(type);

				return std::format("std::tuple<{}>", name);
			}

			[[nodiscard]] static std::string Names(const std::vector<Variable>& variables)
			{
				std::string names;

				for (const auto& variable : variables)
					names += (names.empty() ? "" : ", ") + variable.code;

				return names;
			}
		};
	}

	const Dialect& CppDialect()
	{
		static const Cpp dialect;

		return dialect;
	}

	const Dialect& DialectOf(const Language language)
	{
		switch (language)
		{
		case Language::Rust: return RustDialect();
		case Language::CSharp: return CSharpDialect();
		case Language::Lua: return LuaDialect();
		default: return CppDialect();
		}
	}
}
