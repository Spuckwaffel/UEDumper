#include "Core/Lua/DecryptionDialect.hpp"

#include <format>

namespace DecryptionTranslator
{
	namespace
	{
		constexpr std::string_view reservedNames[]{
			"as",
			"async",
			"await",
			"abstract",
			"become",
			"box",
			"break",
			"const",
			"continue",
			"crate",
			"dyn",
			"else",
			"enum",
			"extern",
			"false",
			"final",
			"fn",
			"for",
			"gen",
			"if",
			"impl",
			"in",
			"let",
			"loop",
			"macro",
			"match",
			"mod",
			"move",
			"mut",
			"override",
			"priv",
			"pub",
			"ref",
			"return",
			"self",
			"Self",
			"static",
			"struct",
			"super",
			"trait",
			"true",
			"try",
			"type",
			"typeof",
			"unsafe",
			"unsized",
			"use",
			"virtual",
			"where",
			"while",
			"yield",
			"bool",
			"u8",
			"u16",
			"u32",
			"u64",
			"i64",
			"str",
			"Vec",
			"Option",
			"Some",
			"None",
			"Ok",
			"Err",
			"String",
			"Default",
			"Clone",
			"Copy",
			"Iterator",
			"BasicTable",
			"Record",
			"Entries",
			"fields",
			"Shared",
			"InitializeScript",
			"signed",
			"rotate_left",
			"rotate_right",
			"byte_swap",
			"carryless_multiply",
			"carryless_multiply_high",
			"shift_left",
			"shift_right",
			"floor_divide",
			"floor_modulo",
			"minimum_integer",
			"maximum_integer",
			"read_unsigned",
			"read_signed",
			"module_base",
			"integer_text",
			"join_texts",
			"text_byte",
			"text_part",
			"text_characters",
			"join_text",
			"steps",
			"width_mask",
			"padded_text",
			"format_integer",
			"format_text",
			"quote_text",
			"read_text",
		};

		constexpr const char* helperFunctions = R"(
type Entries<K, V> = std::sync::Arc<std::sync::Mutex<std::collections::HashMap<K, V>>>;

pub struct BasicTable<K, V>(Option<Entries<K, V>>);

impl<K, V> Clone for BasicTable<K, V> {
    fn clone(&self) -> Self {
        Self(self.0.clone())
    }
}

impl<K, V> Default for BasicTable<K, V> {
    fn default() -> Self {
        Self(None)
    }
}

impl<K: std::hash::Hash + Eq + Clone, V: Clone + Default> BasicTable<K, V> {
    fn from_pairs(pairs: Vec<(K, V)>) -> Self {
        Self(Some(std::sync::Arc::new(std::sync::Mutex::new(pairs.into_iter().collect()))))
    }

    fn get(&self, key: K) -> V {
        self.0.as_ref().and_then(|entries| entries.lock().unwrap().get(&key).cloned()).unwrap_or_default()
    }

    fn has(&self, key: K) -> bool {
        self.0.as_ref().is_some_and(|entries| entries.lock().unwrap().contains_key(&key))
    }

    fn set(&self, key: K, value: V) {
        if let Some(entries) = &self.0 {
            entries.lock().unwrap().insert(key, value);
        }
    }

    fn erase(&self, key: K) {
        if let Some(entries) = &self.0 {
            entries.lock().unwrap().remove(&key);
        }
    }

    fn present(&self) -> bool {
        self.0.is_some()
    }

    fn pairs(&self) -> Vec<(K, V)> {
        self.0.as_ref().map_or_else(Vec::new, |entries| entries.lock().unwrap().iter().map(|(key, value)| (key.clone(), value.clone())).collect())
    }
}

impl<V: Clone + Default> BasicTable<u64, V> {
    fn from_values(values: Vec<V>) -> Self {
        Self::from_pairs((1..).zip(values).collect())
    }

    fn length(&self) -> u64 {
        let mut length = self.0.as_ref().map_or(0, |entries| entries.lock().unwrap().len() as u64);

        while length > 0 && !self.has(length) {
            length -= 1;
        }

        length
    }

    fn sequence(&self) -> Vec<(u64, V)> {
        let mut sequence = Vec::new();

        while self.has(sequence.len() as u64 + 1) {
            let key = sequence.len() as u64 + 1;
            sequence.push((key, self.get(key)));
        }

        sequence
    }
}

pub struct Record<T>(Option<std::sync::Arc<std::sync::Mutex<T>>>);

impl<T> Clone for Record<T> {
    fn clone(&self) -> Self {
        Self(self.0.clone())
    }
}

impl<T> Default for Record<T> {
    fn default() -> Self {
        Self(None)
    }
}

impl<T> Record<T> {
    fn new(fields: T) -> Self {
        Self(Some(std::sync::Arc::new(std::sync::Mutex::new(fields))))
    }

    fn read<R: Default>(&self, read: impl FnOnce(&T) -> R) -> R {
        self.0.as_ref().map_or_else(R::default, |fields| read(&fields.lock().unwrap()))
    }

    fn assign<V>(&self, value: V, assign: impl FnOnce(&mut T, V)) {
        if let Some(fields) = &self.0 {
            assign(&mut fields.lock().unwrap(), value);
        }
    }

    fn present(&self) -> bool {
        self.0.is_some()
    }
}

/// A variable of the script that keeps its value between calls.
struct Shared<T>(std::sync::RwLock<Option<T>>);

impl<T: Clone + Default> Shared<T> {
    const fn new() -> Self {
        Self(std::sync::RwLock::new(None))
    }

    fn value(&self) -> T {
        self.0.read().unwrap().clone().unwrap_or_default()
    }

    fn assign(&self, value: T) {
        *self.0.write().unwrap() = Some(value);
    }
}

const fn signed(value: u64) -> i64 {
    value as i64
}

const fn width_mask(bits: u32) -> u64 {
    u64::MAX >> (64 - bits)
}

const fn rotate_left(bits: u32, value: u64, count: u64) -> u64 {
    let value = value & width_mask(bits);
    let count = (count % bits as u64) as u32;

    if count == 0 {
        return value;
    }

    (value << count | value >> (bits - count)) & width_mask(bits)
}

const fn rotate_right(bits: u32, value: u64, count: u64) -> u64 {
    rotate_left(bits, value, bits as u64 - count % bits as u64)
}

const fn byte_swap(bits: u32, value: u64) -> u64 {
    value.swap_bytes() >> (64 - bits)
}

const fn carryless_multiply(left: u64, right: u64) -> u64 {
    let mut product = 0;
    let mut bit = 0;

    while bit < 64 {
        if (right >> bit) & 1 != 0 {
            product ^= left << bit;
        }

        bit += 1;
    }

    product
}

const fn carryless_multiply_high(left: u64, right: u64) -> u64 {
    let mut product = 0;
    let mut bit = 1;

    while bit < 64 {
        if (right >> bit) & 1 != 0 {
            product ^= left >> (64 - bit);
        }

        bit += 1;
    }

    product
}

const fn shift_left(value: u64, count: u64) -> u64 {
    match signed(count) {
        count @ 0..=63 => value << count,
        count @ -63..=-1 => value >> -count,
        _ => 0,
    }
}

const fn shift_right(value: u64, count: u64) -> u64 {
    shift_left(value, count.wrapping_neg())
}

const fn floor_modulo(left: u64, right: u64) -> u64 {
    if right == 0 {
        return 0;
    }

    let remainder = signed(left).wrapping_rem(signed(right));

    if remainder != 0 && (remainder < 0) != (signed(right) < 0) {
        return (remainder + signed(right)) as u64;
    }

    remainder as u64
}

const fn floor_divide(left: u64, right: u64) -> u64 {
    if right == 0 {
        return 0;
    }

    let quotient = signed(left).wrapping_div(signed(right));
    let remainder = signed(left).wrapping_rem(signed(right));

    if remainder != 0 && (remainder < 0) != (signed(right) < 0) {
        return (quotient - 1) as u64;
    }

    quotient as u64
}

const fn minimum_integer(left: u64, right: u64) -> u64 {
    if signed(left) < signed(right) { left } else { right }
}

const fn maximum_integer(left: u64, right: u64) -> u64 {
    if signed(left) > signed(right) { left } else { right }
}

fn steps(start: u64, limit: u64, step: i64) -> impl Iterator<Item = u64> {
    let limit = signed(limit);

    std::iter::successors(Some(signed(start)), move |value| value.checked_add(step)).take_while(move |value| if step > 0 { *value <= limit } else { *value >= limit }).map(|value| value as u64)
}

fn integer_text(value: u64) -> Vec<u8> {
    signed(value).to_string().into_bytes()
}

fn join_texts(left: &[u8], right: &[u8]) -> Vec<u8> {
    [left, right].concat()
}

fn text_position(text: &[u8], position: u64) -> u64 {
    if signed(position) < 0 { position.wrapping_add(text.len() as u64 + 1) } else { position }
}

fn text_byte(text: &[u8], position: u64) -> u64 {
    let index = text_position(text, position).wrapping_sub(1);

    usize::try_from(index).ok().and_then(|index| text.get(index)).map_or(0, |byte| *byte as u64)
}

fn text_part(text: &[u8], first: u64, last: u64) -> Vec<u8> {
    let begin = signed(text_position(text, first)).max(1);
    let end = signed(text_position(text, last)).min(text.len() as i64);

    if begin > end { Vec::new() } else { text[begin as usize - 1..end as usize].to_vec() }
}

fn text_characters(characters: &[u64]) -> Vec<u8> {
    characters.iter().map(|character| *character as u8).collect()
}

fn join_text(parts: &BasicTable<u64, Vec<u8>>, separator: &[u8]) -> Vec<u8> {
    let parts: Vec<Vec<u8>> = (1..=parts.length()).map(|index| parts.get(index)).collect();

    parts.join(separator)
}

fn padded_text(text: Vec<u8>, flags: u64, width: u64) -> Vec<u8> {
    if text.len() as u64 >= width {
        return text;
    }

    let padding = vec![b' '; (width - text.len() as u64) as usize];

    if flags & 1 != 0 { [text, padding].concat() } else { [padding, text].concat() }
}

fn format_integer(value: u64, flags: u64, width: u64, precision: u64, conversion: u64) -> Vec<u8> {
    let conversion = conversion as u8;

    if conversion == b'c' {
        return padded_text(vec![value as u8], flags, width);
    }

    let is_signed = conversion == b'd' || conversion == b'i';
    let is_negative = is_signed && signed(value) < 0;
    let base = match conversion {
        b'o' => 8,
        b'x' | b'X' => 16,
        _ => 10,
    };
    let digit_characters: &[u8] = if conversion == b'X' { b"0123456789ABCDEF" } else { b"0123456789abcdef" };

    let mut digits = Vec::new();
    let mut magnitude = if is_negative { value.wrapping_neg() } else { value };

    while magnitude != 0 {
        digits.insert(0, digit_characters[(magnitude % base) as usize]);
        magnitude /= base;
    }

    if digits.is_empty() && precision != 0 {
        digits.push(b'0');
    }

    if precision != u64::MAX && (digits.len() as u64) < precision {
        digits = [vec![b'0'; (precision - digits.len() as u64) as usize], digits].concat();
    }

    if flags & 16 != 0 && base == 8 && digits.first() != Some(&b'0') {
        digits.insert(0, b'0');
    }

    let mut prefix: Vec<u8> = if is_negative {
        b"-".to_vec()
    } else if is_signed && flags & 4 != 0 {
        b"+".to_vec()
    } else if is_signed && flags & 8 != 0 {
        b" ".to_vec()
    } else {
        Vec::new()
    };

    if flags & 16 != 0 && base == 16 && value != 0 {
        prefix.extend_from_slice(if conversion == b'X' { b"0X" } else { b"0x" });
    }

    let pads_with_zeros = flags & 2 != 0 && flags & 1 == 0 && precision == u64::MAX;
    let length = (prefix.len() + digits.len()) as u64;

    if pads_with_zeros && length < width {
        digits = [vec![b'0'; (width - length) as usize], digits].concat();
    }

    padded_text([prefix, digits].concat(), flags, width)
}

fn format_text(text: &[u8], flags: u64, width: u64, precision: u64) -> Vec<u8> {
    let end = if precision < text.len() as u64 { precision as usize } else { text.len() };

    padded_text(text[..end].to_vec(), flags, width)
}

fn quote_text(text: &[u8]) -> Vec<u8> {
    let mut quoted = vec![b'"'];

    for (index, &byte) in text.iter().enumerate() {
        let next_is_digit = text.get(index + 1).is_some_and(|next| next.is_ascii_digit());

        if byte == b'"' || byte == b'\\' || byte == b'\n' {
            quoted.extend_from_slice(&[b'\\', byte]);
        } else if byte < 0x20 || byte == 0x7F {
            quoted.push(b'\\');
            quoted.extend_from_slice(if next_is_digit { format!("{:03}", byte) } else { byte.to_string() }.as_bytes());
        } else {
            quoted.push(byte);
        }
    }

    quoted.push(b'"');
    quoted
}

fn read_text(address: u64, maximum: u64, wide: bool) -> Vec<u8> {
    let size: u32 = if wide { 2 } else { 1 };
    let mut units = Vec::new();

    for index in 0..maximum {
        let unit = read_unsigned(size * 8, address.wrapping_add(index * size as u64));

        if unit == 0 {
            break;
        }

        units.push(unit as u16);
    }

    if wide { String::from_utf16_lossy(&units).into_bytes() } else { units.iter().map(|unit| *unit as u8).collect() }
}
)";

		class Rust final : public Dialect
		{
		public:
			[[nodiscard]] std::span<const std::string_view> ReservedNames() const override { return reservedNames; }

			[[nodiscard]] std::string TypeName(const ValueType& type) const override
			{
				switch (type.kind)
				{
				case Type::Boolean: return "bool";
				case Type::Text: return "Vec<u8>";
				case Type::Table: return std::format("BasicTable<{}, {}>", TypeName(type.Key()), TypeName(type.Element()));
				case Type::Record: return std::format("Record<{}>", RecordName(type));
				case Type::Nil: return "()";
				default: return "u64";
				}
			}

			[[nodiscard]] std::string Integer(const std::string& text) const override { return (text.starts_with("0X") ? "0x" + text.substr(2) : text) + "u64"; }

			[[nodiscard]] std::string AllBits() const override { return "u64::MAX"; }

			[[nodiscard]] std::string Text(const std::string& text) const override
			{
				if (text.empty())
					return "Vec::new()";

				std::string escaped;

				for (const auto character : text)
				{
					const auto byte = static_cast<unsigned char>(character);
					const bool isPlain = byte >= 0x20 && byte < 0x7F && character != '"' && character != '\\';

					escaped += isPlain ? std::string(1, character) : std::format("\\x{:02x}", byte);
				}

				return std::format("b\"{}\".to_vec()", escaped);
			}

			[[nodiscard]] std::string Table(const ValueType& type, const std::string& elements) const override { return std::format("{}::from_values(vec![{}])", Path(type), elements); }

			[[nodiscard]] std::string KeyedTable(const ValueType& type, const std::vector<std::pair<std::string, std::string>>& entries) const override
			{
				std::string pairs;

				for (const auto& [key, value] : entries)
					pairs += std::format("{}({}, {})", pairs.empty() ? "" : ", ", key, value);

				return std::format("{}::from_pairs(vec![{}])", Path(type), pairs);
			}

			[[nodiscard]] std::string Record(const ValueType& type, const std::vector<std::string>& values) const override
			{
				std::string fields;

				for (size_t index = 0; index < values.size(); index++)
					fields += std::format("{}{}: {}", index ? ", " : "", type.fields[index], values[index]);

				return std::format("Record::new({} {{ {} }})", RecordName(type), fields);
			}

			[[nodiscard]] std::string RecordDefinition(const ValueType& type) const override
			{
				std::string fields;

				for (size_t index = 0; index < type.fields.size(); index++)
					fields += std::format("\t\tpub {}: {},\n", type.fields[index], TypeName(type.parts[index]));

				return std::format("\t#[derive(Clone, Default)]\n\tpub struct {} {{\n{}\t}}\n", RecordName(type), fields);
			}

			[[nodiscard]] std::string Null(const ValueType&) const override { return "Default::default()"; }

			[[nodiscard]] std::string Value(const Variable& variable) const override
			{
				if (variable.isShared)
					return variable.code + ".value()";

				return variable.type.IsCopyable() ? variable.code : variable.code + ".clone()";
			}

			[[nodiscard]] std::string Place(const Variable& variable) const override { return variable.isShared ? variable.code + ".value()" : variable.code; }

			[[nodiscard]] std::string Borrowed(const Variable& variable) const override { return "&" + Place(variable); }

			[[nodiscard]] std::string Borrowed(const std::string& code) const override { return "&" + code; }

			[[nodiscard]] std::string First(const std::string& values) const override { return values + ".0"; }

			[[nodiscard]] std::string Entry(const std::string& table, const std::string& key) const override { return std::format("{}.get({})", table, key); }

			[[nodiscard]] std::string HasEntry(const std::string& table, const std::string& key) const override { return std::format("{}.has({})", table, key); }

			[[nodiscard]] std::string TableLength(const std::string& table) const override { return table + ".length()"; }

			[[nodiscard]] std::string TextLength(const std::string& text) const override { return std::format("({}.len() as u64)", text); }

			[[nodiscard]] std::string Field(const std::string& record, const std::string& field) const override { return std::format("{}.read(|fields| fields.{}.clone())", record, field); }

			[[nodiscard]] std::string Present(const std::string& handle) const override { return handle + ".present()"; }

			[[nodiscard]] std::string Negated(const std::string& value, bool) const override { return value + ".wrapping_neg()"; }

			[[nodiscard]] std::string Inverted(const std::string& value) const override { return std::format("(!{})", value); }

			[[nodiscard]] std::string Arithmetic(const char operation, const std::string& left, const std::string& right, bool) const override
			{
				switch (operation)
				{
				case '+': return std::format("{}.wrapping_add({})", left, right);
				case '-': return std::format("{}.wrapping_sub({})", left, right);
				case '*': return std::format("{}.wrapping_mul({})", left, right);
				default: return std::format("({} {} {})", left, operation, right);
				}
			}

			[[nodiscard]] std::string Shifted(const std::string& value, const std::string& operation, const int64_t count) const override { return std::format("({} {} {})", value, operation, count); }

			[[nodiscard]] std::string Equal(Type, const std::string& left, const std::string& right, const bool isEqual) const override { return std::format("({} {} {})", left, isEqual ? "==" : "!=", right); }

			[[nodiscard]] std::string Compared(const std::string& operation, const std::string& left, const std::string& right) const override { return std::format("(signed({}) {} signed({}))", left, operation, right); }

			[[nodiscard]] std::string Logical(const bool isAnd, const std::string& left, const std::string& right) const override { return std::format("({} {} {})", left, isAnd ? "&&" : "||", right); }

			[[nodiscard]] std::string Chosen(const ValueType&, const std::string& condition, const std::string& whenTrue, const std::string& whenFalse) const override
			{
				return std::format("(if {} {{ {} }} else {{ {} }})", condition, whenTrue, whenFalse);
			}

			[[nodiscard]] std::string IntegerText(const std::string& value) const override { return std::format("integer_text({})", value); }

			[[nodiscard]] std::string Joined(const std::string& left, const std::string& right) const override { return std::format("join_texts(&{}, &{})", left, right); }

			[[nodiscard]] std::string Helper(const std::string_view name, const std::string& arguments) const override { return std::format("{}({})", SnakeCase(name), arguments); }

			[[nodiscard]] std::string SizedHelper(const std::string_view name, const std::string& bits, const std::string& arguments) const override { return std::format("{}({}, {})", SnakeCase(name), bits, arguments); }

			[[nodiscard]] std::string Characters(const std::string& characters) const override { return std::format("text_characters(&[{}])", characters); }

			[[nodiscard]] std::string Read(const std::string& bits, const bool isSigned, const std::string& address) const override { return std::format("{}({}, {})", isSigned ? "read_signed" : "read_unsigned", bits, address); }

			[[nodiscard]] std::string ModuleBase(const std::string* name) const override { return std::format("module_base(\"{}\")", name ? Escaped(*name) : std::string()); }

			[[nodiscard]] std::string SharedVariable(const Variable& variable) const override { return std::format("static {}: Shared<{}> = Shared::new();", variable.code, TypeName(variable.type)); }

			[[nodiscard]] std::string Constant(const Variable& variable, const std::string& value) const override { return std::format("const {}: {} = {};", variable.code, TypeName(variable.type), value); }

			[[nodiscard]] std::string Function(const std::string& name, const std::vector<Parameter>& parameters, const std::vector<ValueType>& returns, const std::string& body) const override
			{
				std::string signature;

				for (const auto& parameter : parameters)
					signature += std::format("{}mut {}: {}", signature.empty() ? "" : ", ", parameter.code, TypeName(parameter.type));

				std::string returnType;

				for (const auto& type : returns)
					returnType += (returnType.empty() ? "" : ", ") + TypeName(type);

				if (!returns.empty())
					returnType = returns.size() == 1 ? " -> " + returnType : std::format(" -> ({})", returnType);

				return std::format("\tpub fn {}({}){} {{\n{}\t}}\n", name, signature, returnType, body);
			}

			[[nodiscard]] std::string Declared(const Variable& variable, const std::string& value) const override { return std::format("let mut {}: {} = {};", variable.code, TypeName(variable.type), value); }

			[[nodiscard]] std::string DeclaredTogether(const std::vector<Variable>& variables, const std::string& values) const override
			{
				std::string names;

				for (const auto& variable : variables)
					names += (names.empty() ? "mut " : ", mut ") + variable.code;

				return std::format("let ({}) = {};", names, values);
			}

			[[nodiscard]] std::string Assigned(const Variable& variable, const std::string& value) const override
			{
				return variable.isShared ? std::format("{}.assign({});", variable.code, value) : std::format("{} = {};", variable.code, value);
			}

			[[nodiscard]] std::string AssignedTogether(const std::vector<Variable>& variables, const std::string& values, const size_t valueCount) const override
			{
				std::string names;
				std::string assignments;

				for (size_t index = 0; index < valueCount; index++)
				{
					names += (index ? ", " : "") + (index < variables.size() ? std::format("value_{}", index) : std::string("_"));

					if (index < variables.size())
						assignments += " " + Assigned(variables[index], std::format("value_{}", index));
				}

				return std::format("{{ let ({}) = {};{} }}", names, values, assignments);
			}

			[[nodiscard]] std::string EntryAssigned(const std::string& table, const std::string& key, const std::string& value) const override { return std::format("{}.set({}, {});", table, key, value); }

			[[nodiscard]] std::string EntryErased(const std::string& table, const std::string& key) const override { return std::format("{}.erase({});", table, key); }

			[[nodiscard]] std::string FieldAssigned(const std::string& record, const std::string& field, const std::string& value) const override
			{
				return std::format("{}.assign({}, |fields, value| fields.{} = value);", record, value, field);
			}

			[[nodiscard]] std::string Evaluated(const std::string& code) const override { return std::format("let _ = {};", code); }

			[[nodiscard]] std::string If(const std::string& indent, const std::string& condition) const override { return std::format("{}if {} {{\n", indent, condition); }

			[[nodiscard]] std::string ElseIf(const std::string& indent, const std::string& condition) const override { return std::format("{}}} else if {} {{\n", indent, condition); }

			[[nodiscard]] std::string Else(const std::string& indent) const override { return indent + "} else {\n"; }

			[[nodiscard]] std::string While(const std::string& indent, const std::string& condition) const override { return std::format("{}while {} {{\n", indent, condition); }

			[[nodiscard]] std::string For(const std::string& indent, const Loop& loop) const override { return std::format("{}for mut {} in steps({}, {}, {}) {{\n", indent, loop.variable, loop.start, loop.limit, loop.step); }

			[[nodiscard]] std::string ForEach(const std::string& indent, const Iteration& iteration) const override
			{
				return std::format("{}for (mut {}, mut {}) in {}.{}() {{\n", indent, iteration.key, iteration.value, iteration.table, iteration.isOrdered ? "sequence" : "pairs");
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

			[[nodiscard]] std::string ReturnDefault(const std::vector<ValueType>& types) const override { return types.empty() ? "return;" : "return Default::default();"; }

			[[nodiscard]] std::string_view HelperFunctions() const override { return helperFunctions; }

		private:
			[[nodiscard]] std::string Path(const ValueType& type) const
			{
				auto name = TypeName(type);
				name.insert(name.find('<'), "::");

				return name;
			}

			[[nodiscard]] static std::string Escaped(const std::string& text)
			{
				std::string escaped;

				for (const char character : text)
					escaped += character == '"' || character == '\\' ? std::string("\\") + character : std::string(1, character);

				return escaped;
			}

			[[nodiscard]] static std::string SnakeCase(const std::string_view name)
			{
				std::string result;

				for (const char character : name)
				{
					const bool isUpper = character >= 'A' && character <= 'Z';

					if (isUpper && !result.empty())
						result += '_';

					result += isUpper ? static_cast<char>(character - 'A' + 'a') : character;
				}

				return result;
			}
		};
	}

	const Dialect& RustDialect()
	{
		static const Rust dialect;

		return dialect;
	}
}
