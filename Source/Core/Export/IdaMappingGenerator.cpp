#include "Core/Export/IdaMappingGenerator.hpp"

#include "Core/Base/Logger.hpp"
#include "Core/Export/BasicType.hpp"
#include "Core/Objects/UClass.hpp"
#include "Core/Reflection/BasicTypes.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstdint>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace IdaMappingGenerator
{
	namespace
	{
		static_assert(std::endian::native == std::endian::little);

		constexpr uint8_t fileMagic = 0xD7;
		constexpr uint8_t versionWithExecSignatures = 2;
		constexpr uint32_t invalidStringOffset = 0xFFFFFFFF;
		constexpr uint8_t noBitField = 0xFF;
		constexpr uint32_t staticFunctionFlag = 0x2000;
		constexpr uint64_t maximumRva = 0xFFFFFFFF;
		constexpr uint64_t outParameterFlag = 0x100;
		constexpr uint64_t referenceParameterFlag = 0x8000000;
		constexpr size_t maximumStringLength = 0xFFFF;
		constexpr int maximumNameBlocks = 0x2000;
		constexpr char fieldSeparator = '\x1f';
		constexpr char parameterSeparator = '\x1e';

		constexpr std::string_view processEventType = "void __fastcall (*)(UObject *This, UFunction *Function, void *Params);";

		class ByteWriter
		{
		public:
			template <typename T>
			void Write(const T value)
			{
				data.append(reinterpret_cast<const char*>(&value), sizeof(T));
			}

			void WriteBytes(const std::string_view bytes) { data.append(bytes); }

			[[nodiscard]] const std::string& Data() const { return data; }

			[[nodiscard]] uint32_t Size() const { return static_cast<uint32_t>(data.size()); }

		private:
			std::string data;
		};

		class StringTable
		{
		public:
			uint32_t Add(const std::string& text)
			{
				const auto found = offsets.find(text);
				if (found != offsets.end())
					return found->second;

				const auto offset = writer.Size();
				const auto length = std::min(text.size(), maximumStringLength);

				writer.Write(static_cast<uint16_t>(length));
				writer.WriteBytes(std::string_view(text).substr(0, length));

				offsets.emplace(text, offset);

				return offset;
			}

			[[nodiscard]] const ByteWriter& Writer() const { return writer; }

		private:
			ByteWriter writer;
			std::unordered_map<std::string, uint32_t> offsets;
		};

		struct Section
		{
			ByteWriter writer;
			uint32_t count = 0;
		};

		struct MappedMember
		{
			std::string type;
			std::string name;
			int offset = 0;
			int elementSize = 0;
			int elementCount = 1;
			bool isPointer = false;
			uint8_t bitIndex = noBitField;
		};

		struct LayoutSizes
		{
			int pointer = 8;
			int softObjectPtr = 0;
			int lazyObjectPtr = 0;

			[[nodiscard]] int Of(const Reflection::Struct& structure) const
			{
				if (structure.cppName == "FSoftObjectPtr" || structure.cppName == "TSoftObjectPtr" || structure.cppName == "TSoftClassPtr")
					return softObjectPtr;

				if (structure.cppName == "TLazyObjectPtr")
					return lazyObjectPtr;

				return structure.size;
			}
		};

		std::pair<std::string, bool> IdaType(const Reflection::FieldType& type)
		{
			if (type.name == "TEnumAsByte" && !type.subTypes.empty())
				return IdaType(type.subTypes.front());

			if (type.name == "T")
				return { "void", true };

			std::string name = type.name;
			bool isPointer = type.IsPointer();

			if (name.ends_with('*'))
			{
				isPointer = true;
				name.erase(name.find_last_not_of('*') + 1);
			}

			static const std::unordered_map<std::string_view, std::string_view> primitiveTypes{
				{ "void", "void" },
				{ "int", "int" },
				{ "unsigned char", "unsigned __int8" },
				{ "int8_t", "__int8" },
				{ "uint8_t", "unsigned __int8" },
				{ "int16_t", "__int16" },
				{ "uint16_t", "unsigned __int16" },
				{ "int32_t", "int" },
				{ "uint32_t", "unsigned int" },
				{ "int64_t", "__int64" },
				{ "uint64_t", "unsigned __int64" },
				{ "float", "float" },
				{ "double", "double" },
				{ "bool", "bool" },
				{ "char", "char" },
				{ "wchar_t", "wchar_t" },
			};

			const auto primitive = primitiveTypes.find(name);
			if (primitive != primitiveTypes.end())
				return { std::string(primitive->second), isPointer };

			const bool isEnum = name.size() >= 2 && name[0] == 'E' && std::isupper(static_cast<unsigned char>(name[1]));
			if (isEnum)
				return { name, isPointer };

			return { "struct " + name, isPointer };
		}

		std::string MangledName(const std::string& className, const std::string& functionName)
		{
			return std::format("_ZN{}{}{}{}Ev", className.size(), className, functionName.size(), functionName);
		}

		std::string FallbackSignature(const Reflection::Function& function)
		{
			const auto [returnType, returnIsPointer] = IdaType(function.returnType);
			const bool isStatic = function.flags & staticFunctionFlag;

			std::string signature = std::format("{}{}{}{}{}", returnType, fieldSeparator, returnIsPointer ? 1 : 0, fieldSeparator, isStatic ? 1 : 0);

			for (const auto& parameter : function.parameters)
			{
				const auto [parameterType, typeIsPointer] = IdaType(parameter.type);
				const bool isReference = parameter.propertyFlags & (outParameterFlag | referenceParameterFlag);

				signature += std::format("{}{}{}{}{}{}{}{}", parameterSeparator, parameterType, fieldSeparator, parameter.name, fieldSeparator, typeIsPointer || isReference ? 1 : 0, fieldSeparator, std::max(parameter.arrayDim, 1));
			}

			return signature;
		}

		void WriteEnum(Section& section, StringTable& strings, const Reflection::Enum& enumeration)
		{
			if (enumeration.cppName.empty())
				return;

			const bool hasKnownSize = enumeration.size == 1 || enumeration.size == 2 || enumeration.size == 4 || enumeration.size == 8;

			section.writer.Write(strings.Add(enumeration.cppName));
			section.writer.Write(static_cast<uint8_t>(hasKnownSize ? enumeration.size : 1));
			section.writer.Write(static_cast<int32_t>(enumeration.members.size()));

			for (const auto& [valueName, value] : enumeration.members)
			{
				section.writer.Write(strings.Add(valueName));
				section.writer.Write(value);
			}

			section.count++;
		}

		void WriteLayout(Section& section, StringTable& strings, const std::string& name, const std::string& superName, const int size, const std::vector<MappedMember>& members)
		{
			section.writer.Write(strings.Add(name));
			section.writer.Write(superName.empty() ? invalidStringOffset : strings.Add(superName));
			section.writer.Write(static_cast<int32_t>(size));
			section.writer.Write(int32_t{ 0 });
			section.writer.Write(static_cast<int32_t>(members.size()));

			for (const auto& member : members)
			{
				section.writer.Write(strings.Add(member.type));
				section.writer.Write(strings.Add(member.name));
				section.writer.Write(static_cast<int32_t>(member.offset));
				section.writer.Write(static_cast<int32_t>(member.elementSize));
				section.writer.Write(static_cast<int32_t>(member.elementCount));
				section.writer.Write(static_cast<uint8_t>(member.isPointer ? 1 : 0));
				section.writer.Write(member.bitIndex);
			}

			section.count++;
		}

		MappedMember MapMember(const Reflection::Member& member, const int localOffset, const int pointerSize)
		{
			const auto [typeName, typeIsPointer] = IdaType(member.type);

			MappedMember mapped;
			mapped.type = typeName;
			mapped.name = member.name.substr(0, member.name.find('['));
			mapped.offset = localOffset;
			mapped.elementSize = member.size;

			if (member.isBit)
			{
				mapped.bitIndex = static_cast<uint8_t>(member.bitOffset & 0xFF);
				return mapped;
			}

			if (member.arrayDim > 1 && member.size % member.arrayDim == 0)
			{
				mapped.elementCount = member.arrayDim;
				mapped.elementSize = member.size / member.arrayDim;
			}

			mapped.isPointer = typeIsPointer && mapped.elementSize == pointerSize;

			const int basicSize = Reflection::BasicTypes::Size(member.type.name);
			const bool holdsSeveralValues = basicSize > 0 && mapped.elementSize > basicSize && mapped.elementSize % basicSize == 0;

			if (!mapped.isPointer && holdsSeveralValues)
			{
				mapped.elementCount *= mapped.elementSize / basicSize;
				mapped.elementSize = basicSize;
			}

			return mapped;
		}

		void WriteStruct(Section& section, StringTable& strings, const Reflection::Struct& structure, const LayoutSizes& sizes)
		{
			if (structure.cppName.empty())
				return;

			const auto* super = structure.supers.empty() ? nullptr : structure.supers.front();
			const int structureSize = sizes.Of(structure);
			const int superSize = super ? sizes.Of(*super) : 0;
			const int baseSize = superSize > 0 && superSize <= structureSize ? superSize : 0;
			const int localSize = structureSize - baseSize;

			std::vector<const Reflection::Member*> sortedMembers;

			for (const auto& member : structure.definedMembers)
				sortedMembers.push_back(&member);

			std::ranges::stable_sort(sortedMembers, {}, &Reflection::Member::offset);

			std::vector<MappedMember> members;
			int occupiedEnd = 0;

			for (const auto* memberEntry : sortedMembers)
			{
				const auto& member = *memberEntry;
				const int localOffset = member.offset - baseSize;

				const bool fits = localOffset >= 0 && localOffset <= localSize && member.size >= 0 && member.size <= localSize - localOffset;

				if (member.missed || member.name.empty() || !fits || localOffset < occupiedEnd)
					continue;

				members.push_back(MapMember(member, localOffset, sizes.pointer));

				if (!member.isBit)
					occupiedEnd = localOffset + member.size;
			}

			WriteLayout(section, strings, structure.cppName, super ? super->cppName : std::string(), localSize, members);
		}

		void WriteObjectArrayStructs(Section& section, StringTable& strings, const ObjectArrayLayout& layout, const int pointerSize)
		{
			const MappedMember object = layout.packedItems ? MappedMember{ "unsigned __int64", "PackedObject", 0, 8 } : MappedMember{ "struct UObject", "Object", layout.objectPointerOffset, pointerSize, 1, true };

			WriteLayout(section, strings, "FUObjectItem", {}, layout.itemStride, { object });

			const int chunkCount = layout.inlineChunks ? std::max((layout.numElementsOffset - layout.objectsOffset) / pointerSize, 1) : 1;
			const bool pointsToChunks = layout.chunked && !layout.inlineChunks;

			std::vector<MappedMember> members{
				{ pointsToChunks ? "struct FUObjectItem*" : "struct FUObjectItem", "Objects", layout.objectsOffset, pointerSize, chunkCount, true },
			};

			const auto addCount = [&members](const std::string& name, const int offset)
			{
				const bool isTaken = std::ranges::any_of(members, [offset](const MappedMember& member) { return offset < member.offset + member.elementSize * member.elementCount && member.offset < offset + 4; });

				if (offset >= 0 && !isTaken)
					members.push_back({ "int", name, offset, 4 });
			};

			addCount("NumElements", layout.numElementsOffset);
			addCount("MaxElements", layout.maxElementsOffset);

			if (layout.chunked)
			{
				addCount("NumChunks", layout.numChunksOffset);
				addCount("MaxChunks", layout.maxChunksOffset);
			}

			int arraySize = 0;

			for (const auto& member : members)
				arraySize = std::max(arraySize, member.offset + member.elementSize * member.elementCount);

			arraySize = (arraySize + pointerSize - 1) / pointerSize * pointerSize;

			WriteLayout(section, strings, "TUObjectArray", {}, arraySize, members);
		}

		void WriteNamePoolStruct(Section& section, StringTable& strings, const NamePoolLayout& layout, const int pointerSize)
		{
			const MappedMember blocks{ "void", "Blocks", layout.blocksOffset, pointerSize, maximumNameBlocks, true };

			WriteLayout(section, strings, "FNamePool", {}, layout.blocksOffset + pointerSize * maximumNameBlocks, { blocks });
		}

		void WriteGlobal(Section& section, StringTable& strings, const EngineConfig& config, const std::string& name, const std::string& type, const std::string& symbol, const uint64_t imageSize)
		{
			const auto* offset = config.FindOffset(name);

			if (!offset || offset->rva == 0)
				return;

			if (!offset->module.empty())
			{
				Logger::Log(LogLevel::Info, "IDAMAPPINGS", "Skipping the %s global: it lives in %s, and the mappings only hold addresses in the main module", name.c_str(), offset->module.c_str());
				return;
			}

			if (offset->rva >= imageSize)
				return;

			section.writer.Write(static_cast<uint32_t>(offset->rva));
			section.writer.Write(strings.Add(type));
			section.writer.Write(strings.Add(symbol));

			section.count++;
		}

		uint64_t VTableRva(Engine& engine, const Reflection::Struct& structure)
		{
			const auto& module = engine.GetProcess().MainModule();

			const auto defaultObject = UClass(&engine, structure.memoryAddress).DefaultObject();
			if (!defaultObject)
				return 0;

			const auto vtable = engine.GetProcess().Read<uint64_t>(defaultObject.Address());

			if (vtable < module.baseAddress || vtable >= module.baseAddress + module.size)
				return 0;

			return vtable - module.baseAddress;
		}

		void WriteVTables(Section& section, StringTable& strings, Engine& engine, const Reflection::Database& database)
		{
			std::unordered_map<const Reflection::Struct*, uint64_t> vtables;

			for (const auto& package : database.Packages())
			{
				for (const auto& structure : package.classes)
				{
					if (structure.memoryAddress)
						vtables.emplace(&structure, VTableRva(engine, structure));
				}
			}

			for (const auto& [structure, vtable] : vtables)
			{
				if (!vtable)
					continue;

				const auto* super = structure->supers.empty() ? nullptr : structure->supers.front();
				const auto superVTable = super ? vtables.find(super) : vtables.end();

				if (superVTable != vtables.end() && superVTable->second == vtable)
					continue;

				section.writer.Write(static_cast<uint32_t>(vtable));
				section.writer.Write(invalidStringOffset);
				section.writer.Write(strings.Add(structure->cppName + "_VFT"));

				section.count++;
			}
		}

		void WriteExecFunctions(Section& section, StringTable& strings, const Reflection::Struct& structure, const uint64_t imageSize)
		{
			for (const auto& function : structure.functions)
			{
				const bool isNative = function.functionFlags.contains("Native");

				if (function.cppName.empty() || !isNative || function.binaryOffset == 0 || function.binaryOffset >= imageSize)
					continue;

				section.writer.Write(strings.Add(MangledName(structure.cppName, "exec" + function.cppName)));
				section.writer.Write(strings.Add(structure.cppName + "::" + function.cppName));
				section.writer.Write(static_cast<uint32_t>(function.binaryOffset));
				section.writer.Write(invalidStringOffset);
				section.writer.Write(strings.Add(FallbackSignature(function)));

				section.count++;
			}
		}

		void WriteCustomExecFunctions(Section& section, StringTable& strings, const Reflection::Database& database, const uint64_t imageSize)
		{
			const auto functionCounts = database.CustomExecCounts();
			std::unordered_set<uint64_t> writtenOffsets;

			for (const auto& package : database.Packages())
			{
				for (const auto& structure : package.classes)
				{
					for (const auto& function : structure.functions)
					{
						const auto offset = function.customExecOffset;

						if (function.cppName.empty() || offset == 0 || offset >= imageSize || !writtenOffsets.insert(offset).second)
							continue;

						section.writer.Write(strings.Add(MangledName(structure.cppName, function.CustomExecName(functionCounts.at(offset)))));
						section.writer.Write(invalidStringOffset);
						section.writer.Write(static_cast<uint32_t>(offset));
						section.writer.Write(invalidStringOffset);
						section.writer.Write(invalidStringOffset);

						section.count++;
					}
				}
			}
		}
	}

	std::filesystem::path OutputPath(const std::filesystem::path& outputDirectory)
	{
		return outputDirectory / "IDAMappings" / "mappings.idmap";
	}

	bool Generate(const Reflection::Database& database, const EngineConfig& config, Engine* engine, const std::filesystem::path& outputDirectory, DumpProgress& progress)
	{
		const auto path = OutputPath(outputDirectory);

		std::error_code errorCode;
		std::filesystem::create_directories(path.parent_path(), errorCode);

		if (errorCode)
		{
			Logger::Log(LogLevel::Error, "IDAMAPPINGS", "Couldn't create %s: %s", path.parent_path().string().c_str(), errorCode.message().c_str());
			return false;
		}

		constexpr int pointerSize = 8;
		const uint64_t imageSize = engine ? std::min<uint64_t>(engine->GetProcess().MainModule().size, maximumRva) : maximumRva;

		progress.Begin(static_cast<int64_t>(database.Packages().size() * 2 + 1));

		const LayoutSizes sizes{ pointerSize, BasicType::SoftObjectPtrSize(database), BasicType::LazyObjectPtrSize(database) };

		StringTable strings;
		Section enums;
		Section structs;
		Section globals;
		Section vtables;
		Section execFunctions;

		WriteObjectArrayStructs(structs, strings, config.objectArray, pointerSize);

		if (config.namePool.kind == NamePoolKind::Pool)
			WriteNamePoolStruct(structs, strings, config.namePool, pointerSize);

		for (const auto& package : database.Packages())
		{
			progress.Advance();

			for (const auto& enumeration : package.enums)
				WriteEnum(enums, strings, enumeration);

			for (const auto& structure : package.structs)
				WriteStruct(structs, strings, structure, sizes);
		}

		for (const auto& package : database.Packages())
		{
			progress.Advance();

			for (const auto& structure : package.classes)
			{
				WriteStruct(structs, strings, structure, sizes);
				WriteExecFunctions(execFunctions, strings, structure, imageSize);
			}
		}

		WriteCustomExecFunctions(execFunctions, strings, database, imageSize);

		const std::string namesType = config.namePool.kind == NamePoolKind::Pool ? "FNamePool" : config.namePool.kind == NamePoolKind::LegacyOffsets ? "char*" : "TNameEntryArray";

		WriteGlobal(globals, strings, config, "GObjects", "TUObjectArray", "GObjects", imageSize);
		WriteGlobal(globals, strings, config, "GNames", namesType, "GNames", imageSize);
		WriteGlobal(globals, strings, config, "GWorld", "UWorld*", "GWorld", imageSize);
		WriteGlobal(globals, strings, config, "GEngine", "UEngine*", "GEngine", imageSize);
		WriteGlobal(globals, strings, config, "WorldSignificanceManagers", "TMap", "FSignificanceManagerModule::WorldSignificanceManagers", imageSize);
		WriteGlobal(globals, strings, config, "ProcessEvent", std::string(processEventType), "UObject::ProcessEvent", imageSize);

		if (engine)
			WriteVTables(vtables, strings, *engine, database);

		progress.Advance();

		constexpr uint32_t headerSize = 3 + 12 * sizeof(uint32_t);

		const auto& stringData = strings.Writer();

		uint32_t sectionOffset = headerSize + stringData.Size();

		ByteWriter header;
		header.Write(fileMagic);
		header.Write(versionWithExecSignatures);
		header.Write(uint8_t{ 0 });
		header.Write(stringData.Size());
		header.Write(headerSize);

		for (const auto* section : { &enums, &structs, &globals, &vtables, &execFunctions })
		{
			header.Write(section->count);
			header.Write(sectionOffset);

			sectionOffset += section->writer.Size();
		}

		std::ofstream file(path, std::ios::binary);
		if (!file)
		{
			Logger::Log(LogLevel::Error, "IDAMAPPINGS", "Couldn't open %s for writing", path.string().c_str());
			return false;
		}

		file << header.Data() << stringData.Data();

		for (const auto* section : { &enums, &structs, &globals, &vtables, &execFunctions })
			file << section->writer.Data();

		Logger::Log(LogLevel::Info, "IDAMAPPINGS", "Wrote %u enums, %u structs, %u globals, %u vtables and %u exec functions to %s", enums.count, structs.count, globals.count, vtables.count, execFunctions.count, path.string().c_str());

		progress.Finish();

		return static_cast<bool>(file);
	}
}
