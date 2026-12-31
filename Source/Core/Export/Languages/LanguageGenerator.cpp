#include "Core/Export/Languages/LanguageGenerator.hpp"

#include "Core/Base/Logger.hpp"
#include "Core/Export/ExportHelpers.hpp"
#include "Core/Export/FeatureFlags.hpp"
#include "Core/Export/Languages/LanguageTemplate.hpp"
#include "Core/Export/Languages/TypeModel.hpp"
#include "Core/Export/Languages/Writers.hpp"
#include "Core/Export/SdkGenerator.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <ranges>
#include <sstream>

namespace
{
	using Languages::Constant;
	using Languages::ConstantKind;
	using Languages::TypeModel;
	using Languages::Writer;

	const std::string logOrigin = "EXPORT";

	const Writer& WriterFor(const Language language)
	{
		switch (language)
		{
		case Language::Rust: return Languages::RustWriter();
		case Language::CSharp: return Languages::CSharpWriter();
		default: return Languages::LuaWriter();
		}
	}

	MemberOffsets OffsetsOf(const EngineConfig& config)
	{
		auto offsets = MemberOffsets::Compute(config);
		offsets.ApplyOverrides(config.memberOffsetOverrides);

		return offsets;
	}

	Constant Integer(std::string name, const int64_t value)
	{
		return { std::move(name), ConstantKind::Integer, std::to_string(value) };
	}

	Constant Boolean(std::string name, const bool value)
	{
		return { std::move(name), ConstantKind::Boolean, value ? "true" : "false" };
	}

	Constant Address(std::string name, const uint64_t value)
	{
		return { std::move(name), ConstantKind::Address, std::format("0x{:X}", value) };
	}

	Constant Text(std::string name, const std::string_view value)
	{
		std::string escaped;

		for (const char character : value)
		{
			if (character == '"' || character == '\\')
				escaped += '\\';

			escaped += character;
		}

		return { std::move(name), ConstantKind::Text, std::move(escaped) };
	}

	std::vector<Constant> TypeConstants(const TypeModel& model, const Reflection::Database& database, const MemberOffsets& offsets)
	{
		return {
			Integer("pointerSize", model.PointerSize()),
			Integer("nameSize", model.NameSize()),
			Integer("nameComparisonIndexOffset", offsets.name.comparisonIndex),
			Integer("nameNumberOffset", offsets.name.DecodedNumberOffset()),
			Integer("nameDisplayIndexOffset", offsets.name.displayIndex),
			Integer("containerSize", model.ContainerSize()),
			Boolean("compactContainers", database.HasCompactContainers()),
		};
	}

	std::vector<Constant> RuntimeConstants(const Reflection::Database& database, const EngineConfig& config, const MemberOffsets& offsets, const MdkGenerator::TestTarget& target)
	{
		const auto& objectArray = config.objectArray;
		const auto& namePool = config.namePool;

		return {
			Text("processName", target.processName),
			Address("gObjectsRva", target.gObjectsRva),
			Address("gNamesRva", target.gNamesRva),
			Address("gWorldRva", target.gWorldRva),
			Address("gEngineRva", target.gEngineRva),
			Address("worldSignificanceManagersRva", target.worldSignificanceManagersRva),
			Text("gObjectsModule", target.gObjectsModule),
			Text("gNamesModule", target.gNamesModule),
			Text("gWorldModule", target.gWorldModule),
			Text("gEngineModule", target.gEngineModule),
			Text("worldSignificanceManagersModule", target.worldSignificanceManagersModule),
			Boolean("objectsChunked", objectArray.chunked),
			Boolean("objectsInlineChunks", objectArray.inlineChunks),
			Boolean("objectsPackedItems", objectArray.packedItems),
			Integer("objectsOffset", objectArray.objectsOffset),
			Integer("numElementsOffset", objectArray.numElementsOffset),
			Integer("elementsPerChunk", objectArray.elementsPerChunk),
			Integer("itemStride", objectArray.itemStride),
			Integer("objectPointerOffset", objectArray.objectPointerOffset),
			Address("chunkPadding", static_cast<uint64_t>(objectArray.chunkPadding)),
			Address("pointerXorKey", objectArray.pointerXorKey),
			Text("namePoolKind", NamePoolKindName(namePool.kind)),
			Integer("blocksOffset", namePool.blocksOffset),
			Integer("entryHeaderOffset", namePool.entryHeaderOffset),
			Integer("lengthShift", namePool.lengthShift),
			Integer("entryStride", namePool.entryStride),
			Integer("blockBits", namePool.blockBits),
			Integer("legacyChunksOffset", namePool.legacyChunksOffset),
			Integer("legacyNameOffset", namePool.legacyNameOffset),
			Integer("legacyHardcodedNames", namePool.legacyHardcodedNames),
			Boolean("casePreservingName", config.features.casePreservingName),
			Integer("objectClassOffset", offsets.object.classPrivate),
			Integer("objectOuterOffset", offsets.object.outerPrivate),
			Integer("objectNameOffset", offsets.object.namePrivate),
			Integer("structSuperOffset", offsets.structure.superStruct),
			Integer("worldLevelCollectionsOffset", MdkGenerator::WorldLevelCollectionsOffset(database)),
		};
	}

	bool HasTypedMembers(const TypeModel& model, const std::string_view members)
	{
		return std::ranges::all_of(std::views::split(members, ' '), [&model](const auto& part)
		{
			const std::string_view member(part.begin(), part.end());
			const auto dot = member.find('.');
			const auto* field = model.FindField(member.substr(0, dot), member.substr(dot + 1));

			return field && field->bit < 0 && field->type.shape != Languages::Shape::Bytes && field->type.shape != Languages::Shape::RawPointer;
		});
	}

	std::string FilterTemplate(const std::string_view text, const std::string_view comment, const TypeModel& model)
	{
		const auto condition = std::string(comment) + "@if ";
		const auto end = std::string(comment) + "@end";

		std::string result;
		std::vector<bool> kept;

		for (size_t position = 0; position < text.size();)
		{
			const auto lineEnd = std::min(text.find('\n', position), text.size() - 1) + 1;
			const auto line = text.substr(position, lineEnd - position);
			const auto content = line.substr(std::min(line.find_first_not_of(' '), line.size()));

			position = lineEnd;

			if (content.starts_with(condition))
			{
				const auto members = content.substr(condition.size(), content.find_last_not_of("\r\n") + 1 - condition.size());
				kept.push_back(HasTypedMembers(model, members));
				continue;
			}

			if (content.starts_with(end))
			{
				kept.pop_back();
				continue;
			}

			if (std::ranges::all_of(kept, std::identity{}))
				result += line;
		}

		return result;
	}

	std::expected<void, std::string> WriteFile(const std::filesystem::path& path, const std::string_view contents)
	{
		std::error_code errorCode;
		std::filesystem::create_directories(path.parent_path(), errorCode);

		std::ofstream stream(path, std::ios::binary);
		stream.write(contents.data(), static_cast<std::streamsize>(contents.size()));
		stream.close();

		if (!stream)
			return std::unexpected("Couldn't write " + path.string());

		return {};
	}

	std::expected<void, std::string> WriteTemplates(const std::filesystem::path& root, const Writer& writer, const std::string_view output, const TypeModel& model)
	{
		for (const auto folder : { std::string_view("Shared"), output })
		{
			const auto prefix = std::format("{}/{}/", writer.templateFolder, folder);

			for (const auto& file : LanguageTemplate::Files())
			{
				if (!file.path.starts_with(prefix))
					continue;

				if (auto written = WriteFile(root / std::filesystem::path(file.path.substr(prefix.size())), FilterTemplate(file.contents, writer.testComment, model)); !written)
					return written;
			}
		}

		return {};
	}

	std::expected<void, std::string> Generate(const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& root, const Language language, const std::string_view output,
		const MdkGenerator::TestTarget* target, const ExportOptions& options, DumpProgress& progress)
	{
		const auto& writer = WriterFor(language);
		const auto offsets = OffsetsOf(config);

		Logger::Log(LogLevel::Info, logOrigin, "Writing the %s in %s...", std::string(output).c_str(), std::string(Languages::Get(language).name).c_str());

		if (!ExportHelpers::PrepareDirectory(root, logOrigin))
			return std::unexpected("Couldn't create " + root.string());

		TypeModel model(database, offsets, writer.rules);

		if (target)
		{
			const Languages::RuntimeDecryption decryption{
				.plan = DecryptionWriter::Describe(offsets, target->decryption),
				.helpers = target->decryption.source.empty() ? std::string_view() : DecryptionTranslator::HelperFunctions(Languages::Get(language).decryption),
				.source = target->decryption.source,
				.nameSize = model.NameSize(),
			};

			model.AddDecryption(decryption.plan);
			MdkGenerator::WarnUnusedFieldHooks(database, target->decryption.fieldHooks);

			std::ostringstream stream;
			writer.writeDecryption(stream, decryption);

			if (auto written = WriteFile(root / writer.decryptionFile, stream.view()); !written)
				return written;
		}

		if (auto written = WriteTemplates(root, writer, output, model); !written)
			return written;

		auto constants = TypeConstants(model, database, offsets);

		if (target)
		{
			const auto runtimeConstants = RuntimeConstants(database, config, offsets, *target);
			constants.insert(constants.end(), runtimeConstants.begin(), runtimeConstants.end());
		}

		std::ostringstream layout;
		writer.writeLayout(layout, constants);

		if (auto written = WriteFile(root / writer.layoutFile, layout.view()); !written)
			return written;

		const auto packageDirectory = root / writer.packageFolder;
		progress.Begin(static_cast<int64_t>(model.Packages().size()));

		for (const auto& package : model.Packages())
		{
			if (progress.IsCancelled())
				return std::unexpected("Cancelled");

			std::ostringstream stream;
			writer.writePackage(stream, model, package, options);

			if (auto written = WriteFile(packageDirectory / (package.fileName + std::string(writer.fileExtension)), stream.view()); !written)
				return written;

			progress.Advance();
		}

		if (writer.writeIndex)
			writer.writeIndex(root, model);

		progress.Finish();
		return {};
	}
}

std::expected<void, std::string> LanguageGenerator::GenerateSdk(
	const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& outputDirectory, const Language language, const ExportOptions& options, DumpProgress& progress)
{
	if (language == Language::Cpp)
	{
		if (!SdkGenerator::Generate(database, config, outputDirectory, FeatureFlags::Sdk::Stable, {}, options, progress))
			return std::unexpected("Writing the SDK failed. The log has the details.");

		return {};
	}

	return Generate(database, config, outputDirectory / Languages::FolderName("SDK", language), language, "SDK", nullptr, options, progress);
}

std::expected<void, std::string> LanguageGenerator::GenerateMdk(
	const Reflection::Database& database, const EngineConfig& config, const std::filesystem::path& outputDirectory, const Language language, const MdkGenerator::TestTarget& target, const ExportOptions& options, DumpProgress& progress)
{
	if (language == Language::Cpp)
	{
		if (!MdkGenerator::Generate(database, config, outputDirectory, target, options, progress))
			return std::unexpected("Writing the MDK failed. The log has the details.");

		return {};
	}

	return Generate(database, config, outputDirectory / Languages::FolderName("MDK", language), language, "MDK", &target, options, progress);
}
