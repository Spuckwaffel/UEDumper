#include "Core/Lua/DecryptionDialect.hpp"

#include <format>

namespace DecryptionTranslator
{
	namespace
	{
		constexpr std::string_view reservedNames[]{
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
			"BasicTable",
			"Record",
			"MakeRecord",
			"Deref",
			"Present",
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
			"PaddedText",
			"FormatInteger",
			"FormatText",
			"QuoteText",
			"WideText",
			"ReadText",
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

	template <typename Key, typename Element>
	class BasicTable
	{
	public:
		[[nodiscard]] static BasicTable FromValues(const std::initializer_list<Element> values)
		{
			auto table = Created();
			uint64_t key = 1;

			for (const auto& value : values)
				(*table.entries)[key++] = value;

			return table;
		}

		[[nodiscard]] static BasicTable FromPairs(const std::initializer_list<std::pair<Key, Element>> pairs)
		{
			auto table = Created();

			for (const auto& [key, value] : pairs)
				(*table.entries)[key] = value;

			return table;
		}

		[[nodiscard]] Element Get(const Key& key) const
		{
			if (!entries)
				return Element{};

			const auto found = entries->find(key);

			return found == entries->end() ? Element{} : found->second;
		}

		[[nodiscard]] bool Has(const Key& key) const { return entries && entries->contains(key); }

		[[nodiscard]] uint64_t Length() const
		{
			if constexpr (!std::is_same_v<Key, uint64_t>)
				return 0;
			else
			{
				uint64_t length = entries ? entries->size() : 0;

				while (length > 0 && !Has(length))
					length--;

				return length;
			}
		}

		void Set(const Key& key, Element value) const
		{
			if (entries)
				(*entries)[key] = std::move(value);
		}

		void Erase(const Key& key) const
		{
			if (entries)
				entries->erase(key);
		}

		[[nodiscard]] bool IsPresent() const { return entries != nullptr; }

		[[nodiscard]] std::vector<std::pair<Key, Element>> Pairs() const
		{
			if (!entries)
				return {};

			return { entries->begin(), entries->end() };
		}

		[[nodiscard]] std::vector<std::pair<uint64_t, Element>> Sequence() const
		{
			std::vector<std::pair<uint64_t, Element>> sequence;

			for (uint64_t key = 1; Has(key); key++)
				sequence.emplace_back(key, Get(key));

			return sequence;
		}

	private:
		std::shared_ptr<std::unordered_map<Key, Element>> entries;

		[[nodiscard]] static BasicTable Created()
		{
			BasicTable table;
			table.entries = std::make_shared<std::unordered_map<Key, Element>>();

			return table;
		}
	};

	template <typename Key, typename Element>
	bool Present(const BasicTable<Key, Element>& table)
	{
		return table.IsPresent();
	}

	template <typename Fields>
	using Record = std::shared_ptr<Fields>;

	template <typename Fields>
	Record<Fields> MakeRecord(Fields fields)
	{
		return std::make_shared<Fields>(std::move(fields));
	}

	template <typename Fields>
	Fields& Deref(const Record<Fields>& record)
	{
		static thread_local Fields missing;

		if (record)
			return *record;

		missing = Fields{};

		return missing;
	}

	template <typename Fields>
	bool Present(const Record<Fields>& record)
	{
		return record != nullptr;
	}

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

	inline std::string JoinText(const BasicTable<uint64_t, std::string>& parts, const std::string& separator)
	{
		const uint64_t length = parts.Length();
		std::string text;

		for (uint64_t index = 1; index <= length; index++)
			text += (index > 1 ? separator : std::string()) + parts.Get(index);

		return text;
	}

	inline std::string PaddedText(const std::string& text, const uint64_t flags, const uint64_t width)
	{
		if (text.size() >= width)
			return text;

		const std::string padding(static_cast<size_t>(width - text.size()), ' ');

		return (flags & 1) ? text + padding : padding + text;
	}

	inline std::string FormatInteger(const uint64_t value, const uint64_t flags, const uint64_t width, const uint64_t precision, const uint64_t conversion)
	{
		if (conversion == 'c')
			return PaddedText(std::string(1, static_cast<char>(value)), flags, width);

		const bool isSigned = conversion == 'd' || conversion == 'i';
		const bool isNegative = isSigned && Signed(value) < 0;
		const uint64_t base = conversion == 'o' ? 8 : conversion == 'x' || conversion == 'X' ? 16 : 10;
		const char* digitCharacters = conversion == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";

		std::string digits;

		for (uint64_t magnitude = isNegative ? 0 - value : value; magnitude != 0; magnitude /= base)
			digits.insert(digits.begin(), digitCharacters[magnitude % base]);

		if (digits.empty() && precision != 0)
			digits = "0";

		if (precision != ~0ull && digits.size() < precision)
			digits.insert(0, static_cast<size_t>(precision - digits.size()), '0');

		if ((flags & 16) && base == 8 && (digits.empty() || digits.front() != '0'))
			digits.insert(digits.begin(), '0');

		std::string prefix = isNegative ? "-" : isSigned && (flags & 4) ? "+" : isSigned && (flags & 8) ? " " : "";

		if ((flags & 16) && base == 16 && value != 0)
			prefix += conversion == 'X' ? "0X" : "0x";

		const bool padsWithZeros = (flags & 2) && !(flags & 1) && precision == ~0ull;

		if (padsWithZeros && prefix.size() + digits.size() < width)
			digits.insert(0, static_cast<size_t>(width - prefix.size() - digits.size()), '0');

		return PaddedText(prefix + digits, flags, width);
	}

	inline std::string FormatText(const std::string& text, const uint64_t flags, const uint64_t width, const uint64_t precision)
	{
		return PaddedText(precision < text.size() ? text.substr(0, static_cast<size_t>(precision)) : text, flags, width);
	}

	inline std::string QuoteText(const std::string& text)
	{
		std::string quoted = "\"";

		for (size_t index = 0; index < text.size(); index++)
		{
			const auto byte = static_cast<uint8_t>(text[index]);
			const bool nextIsDigit = index + 1 < text.size() && text[index + 1] >= '0' && text[index + 1] <= '9';

			if (byte == '"' || byte == '\\' || byte == '\n')
				quoted += std::string("\\") + text[index];
			else if (byte < 0x20 || byte == 0x7F)
				quoted += "\\" + (nextIsDigit && byte < 100 ? std::string(byte < 10 ? "00" : "0") : std::string()) + std::to_string(byte);
			else
				quoted += text[index];
		}

		return quoted + "\"";
	}

	inline std::string WideText(const std::u16string& wideText)
	{
		std::string text;

		for (size_t index = 0; index < wideText.size(); index++)
		{
			uint32_t codePoint = wideText[index];

			if (codePoint >= 0xD800 && codePoint <= 0xDBFF && index + 1 < wideText.size() && wideText[index + 1] >= 0xDC00 && wideText[index + 1] <= 0xDFFF)
				codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (wideText[++index] - 0xDC00);

			if (codePoint < 0x80)
				text += static_cast<char>(codePoint);
			else if (codePoint < 0x800)
				text += { static_cast<char>(0xC0 | (codePoint >> 6)), static_cast<char>(0x80 | (codePoint & 0x3F)) };
			else if (codePoint < 0x10000)
				text += { static_cast<char>(0xE0 | (codePoint >> 12)), static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)), static_cast<char>(0x80 | (codePoint & 0x3F)) };
			else
				text += { static_cast<char>(0xF0 | (codePoint >> 18)), static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)), static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)), static_cast<char>(0x80 | (codePoint & 0x3F)) };
		}

		return text;
	}

	inline std::string ReadText(const uint64_t address, const uint64_t maximum, const bool wide)
	{
		std::string text;
		std::u16string wideText;

		for (uint64_t index = 0; index < maximum; index++)
		{
			if (wide)
			{
				const auto character = Memory::Read<char16_t>(address + index * 2);

				if (character == 0)
					break;

				wideText += character;
				continue;
			}

			const auto character = Memory::Read<char>(address + index);

			if (character == 0)
				break;

			text += character;
		}

		return wide ? WideText(wideText) : text;
	}
)";

		class Cpp final : public Dialect
		{
		public:
			[[nodiscard]] std::span<const std::string_view> ReservedNames() const override { return reservedNames; }

			[[nodiscard]] bool HasPlainLiterals() const override { return true; }

			[[nodiscard]] std::string TypeName(const ValueType& type) const override
			{
				switch (type.kind)
				{
				case Type::Boolean: return "bool";
				case Type::Text: return "std::string";
				case Type::Table: return std::format("BasicTable<{}, {}>", TypeName(type.Key()), TypeName(type.Element()));
				case Type::Record: return std::format("Record<{}>", RecordName(type));
				case Type::Nil: return "void";
				default: return "uint64_t";
				}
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

			[[nodiscard]] std::string Table(const ValueType& type, const std::string& elements) const override { return std::format("{}::FromValues({{{}}})", TypeName(type), elements.empty() ? "" : " " + elements + " "); }

			[[nodiscard]] std::string KeyedTable(const ValueType& type, const std::vector<std::pair<std::string, std::string>>& entries) const override
			{
				std::string pairs;

				for (const auto& [key, value] : entries)
					pairs += std::format("{}{{ {}, {} }}", pairs.empty() ? "" : ", ", key, value);

				return std::format("{}::FromPairs({{ {} }})", TypeName(type), pairs);
			}

			[[nodiscard]] std::string Record(const ValueType& type, const std::vector<std::string>& values) const override { return std::format("MakeRecord({}{{ {} }})", RecordName(type), Joined(values)); }

			[[nodiscard]] std::string RecordDefinition(const ValueType& type) const override
			{
				std::string fields;

				for (size_t index = 0; index < type.fields.size(); index++)
					fields += std::format("\t\t{} {}{{}};\n", TypeName(type.parts[index]), type.fields[index]);

				return std::format("\tstruct {}\n\t{{\n{}\t}};\n", RecordName(type), fields);
			}

			[[nodiscard]] std::string Null(const ValueType& type) const override { return TypeName(type) + "{}"; }

			[[nodiscard]] std::string First(const std::string& values) const override { return std::format("std::get<0>({})", values); }

			[[nodiscard]] std::string TextLength(const std::string& text) const override { return std::format("static_cast<uint64_t>({}.size())", text); }

			[[nodiscard]] std::string Field(const std::string& record, const std::string& field) const override { return std::format("Deref({}).{}", record, field); }

			[[nodiscard]] std::string Present(const std::string& handle) const override { return std::format("Present({})", handle); }

			[[nodiscard]] std::string Negated(const std::string& value, bool) const override { return std::format("(0 - {})", value); }

			[[nodiscard]] std::string Arithmetic(const char operation, const std::string& left, const std::string& right, bool) const override { return std::format("({} {} {})", left, operation, right); }

			[[nodiscard]] std::string Shifted(const std::string& value, const std::string& operation, const int64_t count) const override { return std::format("({} {} {})", value, operation, count); }

			[[nodiscard]] std::string Equal(Type, const std::string& left, const std::string& right, const bool isEqual) const override { return std::format("({} {} {})", left, isEqual ? "==" : "!=", right); }

			[[nodiscard]] std::string Compared(const std::string& operation, const std::string& left, const std::string& right) const override { return std::format("(Signed({}) {} Signed({}))", left, operation, right); }

			[[nodiscard]] std::string Logical(const bool isAnd, const std::string& left, const std::string& right) const override { return std::format("({} {} {})", left, isAnd ? "&&" : "||", right); }

			[[nodiscard]] std::string Chosen(const ValueType&, const std::string& condition, const std::string& whenTrue, const std::string& whenFalse) const override { return std::format("({} ? {} : {})", condition, whenTrue, whenFalse); }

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

			[[nodiscard]] std::string Function(const std::string& name, const std::vector<Parameter>& parameters, const std::vector<ValueType>& returns, const std::string& body) const override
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

			[[nodiscard]] std::string FieldAssigned(const std::string& record, const std::string& field, const std::string& value) const override { return std::format("Deref({}).{} = {};", record, field, value); }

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

			[[nodiscard]] std::string ForEach(const std::string& indent, const Iteration& iteration) const override
			{
				return std::format("{0}for ([[maybe_unused]] auto [{1}, {2}] : {3}.{4}())\n{0}{{\n", indent, iteration.key, iteration.value, iteration.table, iteration.isOrdered ? "Sequence" : "Pairs");
			}

			[[nodiscard]] std::string Return(const std::vector<std::string>& values) const override
			{
				if (values.empty())
					return "return;";

				if (values.size() == 1)
					return std::format("return {};", values.front());

				return std::format("return {{ {} }};", Joined(values));
			}

			[[nodiscard]] std::string ReturnDefault(const std::vector<ValueType>& types) const override { return types.empty() ? "return;" : "return {};"; }

			[[nodiscard]] std::string_view HelperFunctions() const override { return helperFunctions; }

		private:
			[[nodiscard]] std::string ReturnTypeName(const std::vector<ValueType>& types) const
			{
				if (types.empty())
					return "void";

				if (types.size() == 1)
					return TypeName(types.front());

				std::string name;

				for (const auto& type : types)
					name += (name.empty() ? "" : ", ") + TypeName(type);

				return std::format("std::tuple<{}>", name);
			}

			[[nodiscard]] static std::string Joined(const std::vector<std::string>& values)
			{
				std::string joined;

				for (const auto& value : values)
					joined += (joined.empty() ? "" : ", ") + value;

				return joined;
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

	std::string RecordName(const ValueType& record)
	{
		std::string name;

		for (const auto& field : record.fields)
		{
			name += field;
			name[name.size() - field.size()] = static_cast<char>(field.front() >= 'a' && field.front() <= 'z' ? field.front() - 'a' + 'A' : field.front());
		}

		return name + "Record";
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
