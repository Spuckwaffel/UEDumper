#include "Core/Export/Languages/Writers.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>

namespace Languages
{
	using DecryptionWriter::Wrapper;

	namespace
	{
		constexpr std::array<std::string_view, 53> keywords{
			"as",
			"break",
			"const",
			"continue",
			"crate",
			"else",
			"enum",
			"extern",
			"false",
			"fn",
			"for",
			"if",
			"impl",
			"in",
			"let",
			"loop",
			"match",
			"mod",
			"move",
			"mut",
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
			"type",
			"unsafe",
			"use",
			"where",
			"while",
			"async",
			"await",
			"dyn",
			"abstract",
			"become",
			"box",
			"do",
			"final",
			"macro",
			"override",
			"priv",
			"typeof",
			"unsized",
			"virtual",
			"yield",
			"try",
			"gen",
			"union",
		};

		constexpr std::array<std::string_view, 30> coreTypes{
			"HookFunction",
			"Hooks",
			"MemberHook",
			"NAME_HOOKS",
			"Bool",
			"FName",
			"FString",
			"Interface",
			"Ptr",
			"RawAddress",
			"TArray",
			"TMap",
			"TScriptInterface",
			"TSet",
			"TWeakObjectPtr",
			"UnrealType",
			"Option",
			"Some",
			"None",
			"Vec",
			"String",
			"Box",
			"Copy",
			"Clone",
			"Result",
			"Ok",
			"Err",
			"Default",
			"Drop",
			"Fn",
		};

		constexpr std::array<std::string_view, 4> memberNames{ "base", "read", "write", "zeroed" };

		std::string_view ScalarName(const ScalarKind kind)
		{
			constexpr std::array<std::string_view, 10> names{ "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "f32", "f64" };

			return names[static_cast<size_t>(kind)];
		}

		std::string TypeText(const TypeModel& model, const ValueType& type)
		{
			switch (type.shape)
			{
			case Shape::Bytes: return std::format("[u8; {}]", type.size);
			case Shape::Bool: return "Bool";
			case Shape::Scalar: return std::string(ScalarName(type.scalar));
			case Shape::Enum: return model.NameOf(*type.enumeration);
			case Shape::Pointer: return std::format("Ptr<{}>", model.NameOf(*type.structure));
			case Shape::RawPointer: return "Ptr<u8>";
			case Shape::Struct: return model.NameOf(*type.structure);
			case Shape::Array: return std::format("TArray<{}>", TypeText(model, type.arguments[0]));
			case Shape::Map: return std::format("TMap<{}, {}, {}, {}>", TypeText(model, type.arguments[0]), TypeText(model, type.arguments[1]), type.valueOffset, type.stride);
			case Shape::Set: return std::format("TSet<{}, {}>", TypeText(model, type.arguments[0]), type.stride);
			case Shape::String: return "FString";
			case Shape::Name: return "FName";
			case Shape::WeakPointer: return std::format("TWeakObjectPtr<{}>", model.NameOf(*type.structure));
			case Shape::Interface: return std::format("TScriptInterface<{}>", model.NameOf(*type.structure));
			}

			return std::format("[u8; {}]", type.size);
		}

		int WrittenSize(const ValueType& type)
		{
			return type.shape == Shape::Struct ? std::max(type.structure->maxSize, 1) : type.size;
		}

		std::string HooksText(const TypeModel& model, const Type& type)
		{
			if (model.HooksOf(type).empty())
				return {};

			const auto baseHooks = type.base ? std::format("<{} as UnrealType>::HOOKS", model.NameOf(*type.base)) : std::string("None");

			if (type.hooks.empty())
				return ", " + baseHooks;

			std::string text = ", Some(&Hooks {\n    members: &[\n";

			for (const auto& hook : type.hooks)
				text += std::format("        MemberHook {{ offset: 0x{:X}, size: {}, decrypt: decryption::{} }},\n", hook.offset, hook.size, hook.function);

			return text + std::format("    ],\n    base: {},\n}})", baseHooks);
		}

		void WriteLocatedMembers(std::ostream& stream, const Type& type)
		{
			if (type.locatedMembers.empty())
				return;

			stream << std::format("impl Ptr<{}> {{\n", type.name);

			for (const auto& member : type.locatedMembers)
			{
				switch (member.kind)
				{
				case LocatedKind::Address:
					stream << "    /// Located by the decryption script\n";
					stream << std::format("    pub fn {}(&self) -> u64 {{\n        if self.is_null() {{ 0 }} else {{ decryption::{}(self.address(), 0) }}\n    }}\n\n", member.name, member.function);
					break;

				case LocatedKind::Array: stream << std::format("    pub fn {0}(&self) -> Option<TArray<{1}>> {{\n        TArray::read(self.{0}Address())\n    }}\n\n", member.name, member.typeName); break;

				case LocatedKind::Value:
				{
					const auto numbers = member.function.empty() ? std::string("None") : std::format("Some(({}, decryption::{}))", member.numberSize, member.function);
					stream << std::format("    pub fn {0}(&self) -> Option<{1}> {{\n        read_located(self.{0}Address(), {2})\n    }}\n\n", member.name, member.typeName, numbers);
					break;
				}

				case LocatedKind::PlayerName:
					stream << "    /// Decrypted by the decryption script\n";
					stream << std::format("    pub fn {}(&self) -> Option<String> {{\n        Some(self.member_at::<FString>(0x{:X})?.decrypted(decryption::{}))\n    }}\n\n", member.name, member.offset, member.function);
					break;
				}
			}

			stream << "}\n\n";
		}

		void WriteStruct(std::ostream& stream, const TypeModel& model, const Type& type, const ExportOptions& options)
		{
			if (options.typeComments)
			{
				stream << std::format("/// {} {}\n", type.isObject ? "Class" : "Struct", type.path);
				stream << std::format("/// Size: 0x{:04X} (0x{:06X} - 0x{:06X})\n", type.size - type.baseSize, type.baseSize, type.size);
			}

			stream << std::format("#[repr(C, packed)]\npub struct {} {{\n", type.name);

			if (type.base)
				stream << std::format("    pub base: {},\n", model.NameOf(*type.base));

			std::vector<const Field*> fields;
			std::vector<const Field*> accessors;
			int cursor = type.baseSize;

			const auto writePadding = [&stream, &cursor](const int end)
			{
				if (end > cursor)
					stream << std::format("    _pad_{:X}: [u8; {}],\n", cursor, end - cursor);
			};

			for (const auto& field : type.fields)
			{
				if (field.bit >= 0 || field.offset < cursor)
				{
					accessors.push_back(&field);
					continue;
				}

				writePadding(field.offset);

				auto text = TypeText(model, field.type);
				if (field.count > 1)
					text = std::format("[{}; {}]", text, field.count);

				stream << std::format("    pub {}: {},", field.name, text);

				if (options.offsetComments)
					stream << std::format(" // 0x{:04X} {}", field.offset, field.comment);

				stream << '\n';

				cursor = field.offset + WrittenSize(field.type) * field.count;
				fields.push_back(&field);
			}

			writePadding(type.size);

			stream << "}\n\n";
			stream << std::format("unreal_type!({}, 0x{:X}, \"{}\"{});\n", type.name, type.stride, type.path, HooksText(model, type));

			if (type.base)
				stream << std::format("unreal_base!({}, {});\n", type.name, model.NameOf(*type.base));

			if (!accessors.empty())
			{
				stream << std::format("\nimpl {} {{\n", type.name);

				for (const auto* field : accessors)
				{
					const auto note = options.offsetComments ? std::format(" // 0x{:04X} {}", field->offset, field->comment) : std::string();

					if (field->bit >= 0)
					{
						stream << std::format("    pub fn {}(&self) -> bool {{ read_bit(self, 0x{:X}, {}) }}{}\n", field->name, field->offset, field->bit, note);
						continue;
					}

					auto text = TypeText(model, field->type);
					if (field->count > 1)
						text = std::format("[{}; {}]", text, field->count);

					stream << std::format("    pub fn {}(&self) -> {} {{ read_overlapped(self, 0x{:X}) }}{}\n", field->name, text, field->offset, note);
				}

				stream << "}\n\n";
			}

			WriteLocatedMembers(stream, type);

			if (options.sizeAsserts)
				stream << std::format("check_size!({}, 0x{:X});\n", type.name, type.size);

			if (options.offsetAsserts && !fields.empty())
			{
				stream << std::format("check_offsets!({}, {{", type.name);

				for (const auto* field : fields)
					stream << std::format(" {}: 0x{:X},", field->name, field->offset);

				stream << " });\n";
			}

			if (options.functionComments && !type.source->functions.empty())
			{
				stream << '\n';

				for (const auto& function : type.source->functions)
					stream << std::format("// Function {}\n// {}\n", function.fullName, Signature(function));
			}

			stream << '\n';
		}

		void WriteEnum(std::ostream& stream, const EnumType& type, const ExportOptions& options)
		{
			if (options.typeComments)
				stream << std::format("/// Enum {}\n", type.source->fullName);

			stream << std::format("#[repr(C, packed)]\n#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]\npub struct {}(pub {});\n\n", type.name, ScalarName(type.scalar));
			stream << std::format("impl UnrealType for {} {{}}\n\n", type.name);

			if (!type.entries.empty())
			{
				stream << std::format("impl {} {{\n", type.name);

				for (const auto& entry : type.entries)
					stream << std::format("    pub const {}: Self = Self({});\n", entry.name, EnumLiteral(type.scalar, entry.value));

				stream << "}\n\n";
			}
		}

		void WritePackage(std::ostream& stream, const TypeModel& model, const Package& package, const ExportOptions& options)
		{
			stream << "// Generated by UEDumper\n\n";

			for (const auto& type : package.types)
				WriteStruct(stream, model, type, options);

			for (const auto& type : package.enums)
				WriteEnum(stream, type, options);
		}

		void WriteIndex(const std::filesystem::path& directory, const TypeModel& model)
		{
			std::ofstream stream(directory / "src" / "packages.rs");
			stream << "// Generated by UEDumper\n\nuse crate::*;\n\n";

			for (const auto& package : model.Packages())
				stream << std::format("include!(\"packages/{}.rs\");\n", package.fileName);
		}

		std::string ConstantName(const std::string_view name)
		{
			std::string result;

			for (const char character : name)
			{
				if (character >= 'A' && character <= 'Z')
					result += '_';

				result += character >= 'a' && character <= 'z' ? static_cast<char>(character - 'a' + 'A') : character;
			}

			return result;
		}

		void WriteLayout(std::ostream& stream, const std::vector<Constant>& constants)
		{
			stream << "// Generated by UEDumper\n\n";

			const auto pointerSize = std::ranges::find(constants, "pointerSize", &Constant::name);
			stream << std::format("pub type RawAddress = {};\n\n", pointerSize->value == "4" ? "u32" : "u64");

			for (const auto& constant : constants)
			{
				const auto name = ConstantName(constant.name);

				switch (constant.kind)
				{
				case ConstantKind::Boolean: stream << std::format("pub const {}: bool = {};\n", name, constant.value); break;
				case ConstantKind::Integer: stream << std::format("pub const {}: i32 = {};\n", name, constant.value); break;
				case ConstantKind::Address: stream << std::format("pub const {}: u64 = {};\n", name, constant.value); break;
				case ConstantKind::Text: stream << std::format("pub const {}: &str = \"{}\";\n", name, constant.value); break;
				}
			}
		}

		void WriteDecryption(std::ostream& stream, const RuntimeDecryption& decryption)
		{
			const auto& plan = decryption.plan;
			const bool hasScript = !decryption.source.empty();

			stream << "//! Generated by UEDumper from the decryption script of the game. Without a script, every function returns its value unchanged.\n\n";
			stream << "#![allow(clippy::all, dead_code, non_snake_case, non_upper_case_globals, private_interfaces, unreachable_code, unused_assignments, unused_braces, unused_mut, unused_parens, unused_variables)]\n\n";
			stream << "use crate::types::Hooks;\n";

			const bool hasNameHooks = !plan.nameFields.empty() && !decryption.DecryptsNamesLate();

			if (hasNameHooks)
				stream << "use crate::types::MemberHook;\n";

			if (hasScript)
				stream << "use crate::memory;\n";

			stream << std::format(
				"\npub const HAS_CHARACTER_HOOK: bool = {};\npub const HAS_ITEM_ADDRESS_HOOK: bool = {};\npub const HAS_RESOLVE_HOOK: bool = {};\n\n", !plan.characterFunction.empty(), plan.hasItemAddressHook, !plan.resolveFunction.empty());
			stream << std::format("/// Names stay encrypted until they become text, because their number doesn't fit into an FName.\npub const DECRYPTS_NAMES_LATE: bool = {};\n\n", decryption.DecryptsNamesLate());

			if (!hasNameHooks)
				stream << "pub const NAME_HOOKS: Option<&'static Hooks> = None;\n\n";
			else
				stream << "pub const NAME_HOOKS: Option<&'static Hooks> = Some(&Hooks { members: &[MemberHook { offset: 0, size: 8, decrypt: FNameRecord }], base: None });\n\n";

			stream << std::format("pub fn Initialize() {{{}}}\n\n", hasScript ? "\n    script::InitializeScript();\n" : "");

			const auto writeFunction = [&stream](const Wrapper& wrapper)
			{
				auto body = wrapper.hookFunction.empty() ? std::string("value") : std::format("script::{}(value, address)", wrapper.hookFunction);

				if (wrapper.isName)
					body = std::format("FNameRecord({}, address)", body);

				stream << std::format("pub fn {}(value: u64, address: u64) -> u64 {{\n    {}\n}}\n\n", wrapper.name, body);
			};

			for (const auto& point : plan.points)
				writeFunction(point);

			stream << std::format("pub fn FNameCharacter(character: u64, position: u64, length: u64, wide: bool) -> u64 {{\n    {}\n}}\n\n",
				plan.characterFunction.empty() ? "character" : std::format("script::{}(character, position, length, wide)", plan.characterFunction));

			stream << std::format("pub fn FNameEntry(bytes: Vec<u8>, index: u64) -> Vec<u8> {{\n    {}\n}}\n\n", plan.entryFunction.empty() ? "bytes" : std::format("script::{}(bytes, index)", plan.entryFunction));
			stream << std::format("pub fn GNamesResolve(index: u64) -> Vec<u8> {{\n    {}\n}}\n\n", plan.resolveFunction.empty() ? "let _ = index;\n    Vec::new()" : std::format("script::{}(index)", plan.resolveFunction));

			stream << "pub fn FNameRecord(value: u64, address: u64) -> u64 {\n    let mut record = value;\n\n";

			for (const auto& field : plan.nameFields)
			{
				stream << std::format("    let field = script::{}((value >> {}) & 0xFFFF_FFFF, address.wrapping_add({})) & 0xFFFF_FFFF;\n", field.hookFunction, field.offset * 8, field.offset);
				stream << std::format("    record = (record & !(0xFFFF_FFFF << {0})) | (field << {0});\n\n", field.decodedOffset * 8);
			}

			stream << "    record\n}\n";

			for (const auto& member : plan.members)
			{
				stream << '\n';
				writeFunction(member);
			}

			if (!hasScript)
				return;

			stream << "fn read_unsigned(bits: u32, address: u64) -> u64 {\n    let mut bytes = [0u8; 8];\n    memory::read_bytes(address, &mut bytes[..bits as usize / 8]);\n\n    u64::from_le_bytes(bytes)\n}\n\n";
			stream << "fn read_signed(bits: u32, address: u64) -> u64 {\n    let unused_bits = 64 - bits;\n\n    (((read_unsigned(bits, address) << unused_bits) as i64) >> unused_bits) as u64\n}\n\n";
			stream << "fn module_base(name: &str) -> u64 {\n    memory::module_base(name).unwrap_or(0)\n}\n\n";
			stream << IndentWithSpaces(decryption.helpers) << "\nmod script {\n    use super::*;\n\n" << IndentWithSpaces(decryption.source) << "}\n";
		}
	}

	const Writer& RustWriter()
	{
		static const Writer writer{
			.rules = { .keywords = keywords, .coreTypes = coreTypes, .memberNames = memberNames },
			.templateFolder = "Rust",
			.packageFolder = "src/packages",
			.fileExtension = ".rs",
			.layoutFile = "src/layout.rs",
			.testComment = "//",
			.decryptionFile = "src/decryption.rs",
			.writePackage = WritePackage,
			.writeIndex = WriteIndex,
			.writeLayout = WriteLayout,
			.writeDecryption = WriteDecryption,
		};

		return writer;
	}
}
