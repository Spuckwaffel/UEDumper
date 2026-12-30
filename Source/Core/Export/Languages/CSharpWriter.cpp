#include "Core/Export/Languages/Writers.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <unordered_set>

namespace Languages
{
	namespace
	{
		constexpr std::array<std::string_view, 77> keywords{
			"abstract",
			"as",
			"base",
			"bool",
			"break",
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
		};

		constexpr std::array<std::string_view, 29> coreTypes{
			"Decryption",
			"DecryptionHelpers",
			"DecryptionScript",
			"ElementDecryptor",
			"Element",
			"ElementReader",
			"FName",
			"FString",
			"Layout",
			"Memory",
			"Runtime",
			"TArray",
			"TMap",
			"TScriptInterface",
			"TSet",
			"TWeakObjectPtr",
			"UnrealObject",
			"UnrealType",
			"Unreal",
			"FieldOffset",
			"StructLayout",
			"LayoutKind",
			"AttachError",
			"AttachException",
			"ReadOnlySpan",
			"KeyValuePair",
			"System",
			"FieldOffsetAttribute",
			"StructLayoutAttribute",
		};

		constexpr std::array<std::string_view, 20> memberNames{
			"DecryptMembers",
			"Address",
			"Cast",
			"Data",
			"Equals",
			"Finalize",
			"GetHashCode",
			"GetType",
			"MemberwiseClone",
			"ObjectSize",
			"Path",
			"ReferenceEquals",
			"Refresh",
			"SetBit",
			"SetObject",
			"SetValue",
			"ToString",
			"value__",
			"Reload",
			"Bytes",
		};

		std::string_view ScalarName(const ScalarKind kind)
		{
			constexpr std::array<std::string_view, 10> names{ "sbyte", "short", "int", "long", "byte", "ushort", "uint", "ulong", "float", "double" };

			return names[static_cast<size_t>(kind)];
		}

		class TypeWriter
		{
		public:
			TypeWriter(std::ostream& stream, const TypeModel& model, const Type& type, const ExportOptions& options) : stream(stream), model(model), type(type), options(options) {}

			void Write(const std::vector<const Type*>& lineage)
			{
				for (const auto* ancestor : lineage)
				{
					for (const auto& field : ancestor->fields)
						hiddenNames.insert(field.name);
				}

				if (options.typeComments)
				{
					stream << std::format("/// <summary>{} {}</summary>\n", type.isObject ? "Class" : "Struct", type.path);
					stream << std::format("/// <remarks>Size: 0x{:04X} (0x{:06X} - 0x{:06X})</remarks>\n", type.size - type.baseSize, type.baseSize, type.size);
				}

				if (type.isObject)
				{
					stream << std::format("[UnrealType(\"{}\", 0x{:X})]\npublic partial class {} : {}\n{{\n", type.path, type.stride, type.name, type.base ? TypeName(model.NameOf(*type.base)) : "UnrealObject");
					stream << std::format("    protected override int ObjectSize => 0x{:X};\n", type.size);
				}
				else
				{
					stream << std::format("[UnrealType(\"{}\", 0x{:X})]\n[StructLayout(LayoutKind.Explicit, Size = 0x{:X}, Pack = 1)]\npublic partial struct {}\n{{\n", type.path, type.stride, type.size, type.name);
				}

				NameSet names(memberNames);
				(void)names.Add(type.name);

				if (type.isObject)
				{
					WriteFields(type, names);
				}
				else
				{
					for (auto ancestor = lineage.rbegin(); ancestor != lineage.rend(); ++ancestor)
						WriteFields(**ancestor, names);
				}

				WriteDecryption(names);

				if (options.functionComments && !type.source->functions.empty())
				{
					stream << '\n';

					for (const auto& function : type.source->functions)
						stream << std::format("    // Function {}\n    // {}\n", function.fullName, Signature(function));
				}

				stream << "}\n\n";
			}

		private:
			[[nodiscard]] std::string TypeName(const std::string& name) const { return hiddenNames.contains(name) ? "global::Unreal." + name : name; }

			[[nodiscard]] std::string ValueText(const ValueType& value) const
			{
				switch (value.shape)
				{
				case Shape::Bytes: return "byte[]";
				case Shape::Bool: return "bool";
				case Shape::Scalar: return std::string(ScalarName(value.scalar));
				case Shape::Enum: return TypeName(model.NameOf(*value.enumeration));
				case Shape::Pointer: return model.IsObject(*value.structure) ? TypeName(model.NameOf(*value.structure)) + "?" : "ulong";
				case Shape::RawPointer: return "ulong";
				case Shape::Struct: return TypeName(model.NameOf(*value.structure));
				case Shape::Array: return std::format("{}<{}>", TypeName("TArray"), ValueText(value.arguments[0]));
				case Shape::Map: return std::format("{}<{}, {}>", TypeName("TMap"), ValueText(value.arguments[0]), ValueText(value.arguments[1]));
				case Shape::Set: return std::format("{}<{}>", TypeName("TSet"), ValueText(value.arguments[0]));
				case Shape::String: return "string";
				case Shape::Name: return TypeName("FName");
				case Shape::WeakPointer: return TypeName("TWeakObjectPtr");
				case Shape::Interface: return TypeName(model.NameOf(*value.structure)) + "?";
				}

				return "byte[]";
			}

			[[nodiscard]] std::string ReaderText(const ValueType& value) const
			{
				const auto element = TypeName("Element");

				switch (value.shape)
				{
				case Shape::Bytes: return element + ".Bytes";
				case Shape::Bool: return element + ".Bool";
				case Shape::Pointer:
					if (!model.IsObject(*value.structure))
						return element + ".Pointer";

					return std::format("{}.Object<{}>", element, TypeName(model.NameOf(*value.structure)));
				case Shape::Interface: return std::format("{}.Object<{}>", element, TypeName(model.NameOf(*value.structure)));
				case Shape::RawPointer: return element + ".Pointer";
				case Shape::String: return element + ".String";
				case Shape::Array:
				case Shape::Map:
				case Shape::Set: return std::format("static data => new {}{}", ValueText(value), ReadText(value, "data").substr(3));
				default: return std::format("{}.Value<{}>", element, ValueText(value));
				}
			}

			[[nodiscard]] std::string DecryptorText(const ValueType& value, const std::string_view parameter) const
			{
				if (!model.HasHooks(value))
					return {};

				if (value.shape == Shape::Name)
					return std::format(", {}: {}.Name", parameter, TypeName("Decryption"));

				return std::format(", {}: {}.DecryptMembers", parameter, TypeName(model.NameOf(*value.structure)));
			}

			void WriteDecryption(NameSet& names)
			{
				const auto hooks = type.isObject ? type.hooks : model.HooksOf(type);

				if (!hooks.empty())
				{
					stream << (type.isObject ? "\n    protected override void DecryptMembers(Span<byte> data)\n    {\n        base.DecryptMembers(data);\n\n"
											 : "\n    internal static void DecryptMembers(Span<byte> data, ulong address)\n    {\n");

					for (const auto& hook : hooks)
						stream << std::format("        {}.Decrypt(data, 0x{:X}, {}, {}, {}.{});\n", TypeName("Element"), hook.offset, hook.size, type.isObject ? "Address" : "address", TypeName("Decryption"), hook.function);

					stream << "    }\n";
				}

				for (const auto& member : type.locatedMembers)
				{
					const auto name = names.Add(member.name);
					const auto function = member.function.empty() ? std::string("null") : std::format("{}.{}", TypeName("Decryption"), member.function);
					const auto element = TypeName("Element");

					switch (member.kind)
					{
					case LocatedKind::Address: stream << std::format("\n    /// <summary>Located by the decryption script</summary>\n    public ulong {}() => {}(Address, 0);\n", name, function); break;
					case LocatedKind::Array: stream << std::format("\n    public {0}<{1}> {2}() => {3}.LocatedArray<{1}>({2}Address(), 0x{4:X});\n", TypeName("TArray"), TypeName(member.typeName), name, element, member.stride); break;
					case LocatedKind::Value: stream << std::format("\n    public {0} {1}() => {2}.Located<{0}>({1}Address(), {3}, {4});\n", TypeName(member.typeName), name, element, member.numberSize, function); break;
					case LocatedKind::PlayerName:
						stream << std::format(
							"\n    /// <summary>Decrypted by the decryption script</summary>\n    public string {}() => {}.DecryptedString(Data(0x{:X}, 0x{:X}), {});\n", name, element, member.offset, model.PointerSize() + 8, function);
						break;
					}
				}
			}

			[[nodiscard]] static bool IsPlain(const ValueType& value) { return value.shape == Shape::Scalar || value.shape == Shape::Enum || value.shape == Shape::Struct || value.shape == Shape::Name || value.shape == Shape::WeakPointer; }

			[[nodiscard]] std::string ReadText(const ValueType& value, const std::string& data) const
			{
				switch (value.shape)
				{
				case Shape::Array:
				case Shape::Set: return std::format("new({}, 0x{:X}, {}, {}{})", data, value.stride, value.arguments[0].size, ReaderText(value.arguments[0]), DecryptorText(value.arguments[0], "decryptor"));
				case Shape::Map:
					return std::format("new({}, 0x{:X}, 0x{:X}, {}, {}, {}, {}{}{})", data, value.stride, value.valueOffset, value.arguments[0].size, value.arguments[1].size, ReaderText(value.arguments[0]), ReaderText(value.arguments[1]),
						DecryptorText(value.arguments[0], "keyDecryptor"), DecryptorText(value.arguments[1], "valueDecryptor"));
				default: return std::format("{}({})", ReaderText(value), data);
				}
			}

			void WriteFields(const Type& owner, NameSet& names)
			{
				for (const auto& field : owner.fields)
				{
					const auto name = names.Add(field.name);

					if (options.offsetComments)
						stream << std::format("\n    /// <summary>0x{:04X} {}</summary>\n", field.offset, Escape(field.comment));
					else
						stream << '\n';

					if (type.isObject)
						WriteProperty(field, name);
					else
						WriteStructField(field, name);
				}
			}

			void WriteProperty(const Field& field, const std::string& name)
			{
				if (field.bit >= 0)
				{
					stream << std::format("    public bool {0} {{ get => (Data(0x{1:X}, 1)[0] >> {2} & 1) != 0; set => SetBit(0x{1:X}, {2}, value); }}\n", name, field.offset, field.bit);
					return;
				}

				const auto data = std::format("Data(0x{:X}, 0x{:X})", field.offset, field.Size());

				if (field.count > 1)
				{
					WriteFixedArray(field, name, data);
					return;
				}

				const auto text = ValueText(field.type);

				if (model.IsEncrypted(type, field))
				{
					stream << std::format("    public {} {} => {};\n", text, name, ReadText(field.type, data));
					return;
				}

				if (IsPlain(field.type))
					stream << std::format("    public {0} {1} {{ get => {2}.Value<{0}>({3}); set => SetValue(0x{4:X}, value); }}\n", text, name, TypeName("Element"), data, field.offset);
				else if (field.type.shape == Shape::Bool)
					stream << std::format("    public bool {} {{ get => {}; set => SetValue(0x{:X}, (byte)(value ? 1 : 0)); }}\n", name, ReadText(field.type, data), field.offset);
				else if (field.type.shape == Shape::Pointer && model.IsObject(*field.type.structure))
					stream << std::format("    public {} {} {{ get => {}; set => SetObject(0x{:X}, value); }}\n", text, name, ReadText(field.type, data), field.offset);
				else
					stream << std::format("    public {} {} => {};\n", text, name, ReadText(field.type, data));
			}

			void WriteStructField(const Field& field, const std::string& name)
			{
				if (field.bit < 0 && field.count == 1 && IsPlain(field.type))
				{
					stream << std::format("    [FieldOffset(0x{:X})]\n    public {} {};\n", field.offset, ValueText(field.type), name);
					return;
				}

				const auto data = std::format("{}.Part(in this, 0x{:X}, 0x{:X})", TypeName("Element"), field.offset, field.Size());

				if (field.bit >= 0)
					stream << std::format("    public bool {} => ({}[0] >> {} & 1) != 0;\n", name, data, field.bit);
				else if (field.count > 1)
					WriteFixedArray(field, name, data);
				else
					stream << std::format("    public {} {} => {};\n", ValueText(field.type), name, ReadText(field.type, data));
			}

			void WriteFixedArray(const Field& field, const std::string& name, const std::string& data)
			{
				const auto text = ValueText(field.type);
				stream << std::format("    public {}[] {} => {}.Fixed({}, {}, {});\n", text, name, TypeName("Element"), data, field.count, ReaderText(field.type));
			}

			[[nodiscard]] static std::string Escape(const std::string& text)
			{
				std::string result;

				for (const char character : text)
				{
					switch (character)
					{
					case '<': result += "&lt;"; break;
					case '>': result += "&gt;"; break;
					case '&': result += "&amp;"; break;
					default: result += character; break;
					}
				}

				return result;
			}

			std::ostream& stream;
			const TypeModel& model;
			const Type& type;
			const ExportOptions& options;
			std::unordered_set<std::string> hiddenNames;
		};

		void WritePackage(std::ostream& stream, const TypeModel& model, const Package& package, const ExportOptions& options)
		{
			stream << "// <auto-generated>Generated by UEDumper</auto-generated>\n#nullable enable\n#pragma warning disable CS0108, CS8981, CS1591\n\nusing System.Runtime.InteropServices;\n\nnamespace Unreal;\n\n";

			for (const auto& type : package.types)
			{
				std::vector<const Type*> lineage;

				for (const auto* ancestor = &type; ancestor; ancestor = ancestor->base ? model.Find(*ancestor->base) : nullptr)
					lineage.push_back(ancestor);

				TypeWriter(stream, model, type, options).Write(lineage);
			}

			for (const auto& type : package.enums)
			{
				if (options.typeComments)
					stream << std::format("/// <summary>Enum {}</summary>\n", type.source->fullName);

				stream << std::format("public enum {} : {}\n{{\n", type.name, ScalarName(type.scalar));

				for (const auto& entry : type.entries)
					stream << std::format("    {} = {},\n", entry.name, EnumLiteral(type.scalar, entry.value));

				stream << "}\n\n";
			}
		}

		void WriteLayout(std::ostream& stream, const std::vector<Constant>& constants)
		{
			stream << "// <auto-generated>Generated by UEDumper</auto-generated>\n\nnamespace Unreal;\n\npublic static class Layout\n{\n";

			for (const auto& constant : constants)
			{
				auto name = constant.name;
				name.front() = static_cast<char>(name.front() - 'a' + 'A');

				switch (constant.kind)
				{
				case ConstantKind::Boolean: stream << std::format("    public static readonly bool {} = {};\n", name, constant.value); break;
				case ConstantKind::Integer: stream << std::format("    public const int {} = {};\n", name, constant.value); break;
				case ConstantKind::Address: stream << std::format("    public const ulong {} = {};\n", name, constant.value); break;
				case ConstantKind::Text: stream << std::format("    public const string {} = \"{}\";\n", name, constant.value); break;
				}
			}

			stream << "}\n";
		}

		void WriteDecryption(std::ostream& stream, const RuntimeDecryption& decryption)
		{
			const auto& plan = decryption.plan;
			const bool hasScript = !decryption.source.empty();

			stream
				<< "// <auto-generated>Generated by UEDumper from the decryption script of the game</auto-generated>\n#nullable enable\n#pragma warning disable CS0162, CS0164, CS0168, CS0169, CS0219, CS0414, CS0649, CS1591, CS1717, CS8321\n\n";

			if (hasScript)
				stream << "using static Unreal.DecryptionHelpers;\n\n";

			stream << "namespace Unreal;\n\n/// <summary>Without a decryption script, every function returns its value unchanged.</summary>\npublic static class Decryption\n{\n";
			stream << std::format("    public static readonly bool HasCharacterHook = {};\n\n    public static readonly bool HasItemAddressHook = {};\n\n    public static readonly bool HasResolveHook = {};\n\n",
				!plan.characterFunction.empty(), plan.hasItemAddressHook, !plan.resolveFunction.empty());
			stream << std::format(
				"    /// <summary>Names stay encrypted until they become text, because their number doesn't fit into an FName.</summary>\n    public static readonly bool DecryptsNamesLate = {};\n\n", decryption.DecryptsNamesLate());
			stream << std::format("    public static void Initialize()\n    {{\n{}    }}\n\n", hasScript ? "        DecryptionScript.InitializeScript();\n" : "");

			const auto writeFunction = [&stream](const DecryptionWriter::Wrapper& wrapper)
			{
				auto body = wrapper.hookFunction.empty() ? std::string("value") : std::format("DecryptionScript.{}(value, address)", wrapper.hookFunction);

				if (wrapper.isName)
					body = std::format("FNameRecord({}, address)", body);

				stream << std::format("    public static ulong {}(ulong value, ulong address) => {};\n\n", wrapper.name, body);
			};

			for (const auto& point : plan.points)
				writeFunction(point);

			for (const auto& member : plan.members)
				writeFunction(member);

			stream << std::format("    public static ulong FNameCharacter(ulong character, ulong position, ulong length, bool wide) => {};\n\n",
				plan.characterFunction.empty() ? "character" : std::format("DecryptionScript.{}(character, position, length, wide)", plan.characterFunction));

			stream << std::format("    public static byte[] FNameEntry(byte[] bytes, ulong index) => {};\n\n", plan.entryFunction.empty() ? "bytes" : std::format("DecryptionScript.{}(bytes, index)", plan.entryFunction));
			stream << std::format("    public static byte[] GNamesResolve(ulong index) => {};\n\n", plan.resolveFunction.empty() ? "Array.Empty<byte>()" : std::format("DecryptionScript.{}(index)", plan.resolveFunction));
			stream << std::format("    public static void Name(Span<byte> data, ulong address) => Element.Decrypt(data, 0, {}, address, FNameRecord);\n\n", std::min(decryption.nameSize, 8));
			stream << "    public static ulong FNameRecord(ulong value, ulong address)\n    {\n        var record = value;\n";

			for (const auto& field : plan.nameFields)
			{
				stream << std::format("\n        var field{0} = DecryptionScript.{1}((value >> {2}) & 0xFFFFFFFF, unchecked(address + {3})) & 0xFFFFFFFF;\n", field.name, field.hookFunction, field.offset * 8, field.offset);
				stream << std::format("        record = (record & ~(0xFFFFFFFFUL << {0})) | (field{1} << {0});\n", field.decodedOffset * 8, field.name);
			}

			stream << "\n        return record;\n    }\n}\n";

			if (!hasScript)
				return;

			stream << '\n' << IndentWithSpaces(decryption.helpers) << "\ninternal static class DecryptionScript\n{\n";
			stream
				<< "    private static ulong ReadUnsigned(int bits, ulong address)\n    {\n        Span<byte> bytes = stackalloc byte[8];\n        bytes.Clear();\n        Memory.Read(address, bytes[..(bits / 8)]);\n\n        return Element.Value<ulong>(bytes);\n    }\n\n";
			stream
				<< "    private static ulong ReadSigned(int bits, ulong address)\n    {\n        var unusedBits = 64 - bits;\n\n        return unchecked((ulong)((long)(ReadUnsigned(bits, address) << unusedBits) >> unusedBits));\n    }\n\n";
			stream << "    private static ulong ModuleBase(string name) => Memory.ModuleBase(name);\n\n";
			stream << IndentWithSpaces(decryption.source) << "}\n";
		}
	}

	const Writer& CSharpWriter()
	{
		static const Writer writer{
			.rules = { .keywords = keywords, .coreTypes = coreTypes, .memberNames = memberNames, .rejectsOwnTypeName = true },
			.templateFolder = "CSharp",
			.packageFolder = "Unreal/Packages",
			.fileExtension = ".cs",
			.layoutFile = "Unreal/Layout.cs",
			.testComment = "//",
			.decryptionFile = "Unreal/Decryption.cs",
			.writePackage = WritePackage,
			.writeIndex = nullptr,
			.writeLayout = WriteLayout,
			.writeDecryption = WriteDecryption,
		};

		return writer;
	}
}
