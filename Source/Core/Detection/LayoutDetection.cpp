#include "Core/Detection/LayoutDetection.hpp"

#include "Core/Base/Logger.hpp"
#include "Core/Detection/NameFlagsDetection.hpp"
#include "Core/Detection/NamePoolDetection.hpp"
#include "Core/Detection/ObjectArrayDetection.hpp"
#include "Core/Layout/MemberOffsets.hpp"

#include <format>
#include <vector>

namespace
{
	int ObjectNameOffset(const EngineConfig& config)
	{
		auto offsets = MemberOffsets::Compute(config);
		offsets.ApplyOverrides(config.memberOffsetOverrides);

		return offsets.object.namePrivate;
	}

	std::string DescribeLayouts(const EngineConfig& config)
	{
		const auto& names = config.namePool;
		const auto& objects = config.objectArray;

		std::string namesText;

		if (names.IsLegacy())
			namesText = std::format("Names: {} array with the name at +0x{:X}", NamePoolKindName(names.kind), names.legacyNameOffset);
		else
			namesText = std::format("Names: Blocks at +0x{:X}, header +0x{:X}, length >> {}, stride {}, {} block bits", names.blocksOffset, names.entryHeaderOffset, names.lengthShift, names.entryStride, names.blockBits);

		const char* packedText = objects.packedItems ? " (packed)" : "";

		std::string objectsText;

		if (objects.chunked)
			objectsText = std::format("Objects: chunked, {} per chunk, item 0x{:X} with UObject* at +0x{:X}{}", objects.elementsPerChunk, objects.itemStride, objects.objectPointerOffset, packedText);
		else
			objectsText = std::format("Objects: flat, item 0x{:X} with UObject* at +0x{:X}{}", objects.itemStride, objects.objectPointerOffset, packedText);

		const std::string flagsText = std::format("FName: case preserving {}, outline number {}", config.features.casePreservingName ? "on" : "off", config.features.outlineNumber ? "on" : "off");

		return namesText + ". " + objectsText + ". " + flagsText + ".";
	}
}

std::expected<std::string, std::string> LayoutDetection::Run(const Process& process, const uint64_t gNames, const uint64_t gObjects, EngineConfig& config, const Decryption* decryption)
{
	if (!config.detectNamePool && !config.detectObjectArray)
		return "Auto-detection is off for both layouts.";

	std::string failures;

	if (config.detectObjectArray)
	{
		auto objectLayout = config.objectArray;

		if (gObjects && ObjectArrayDetection::DetectObjectArray(process, gObjects, objectLayout, decryption))
			config.objectArray = objectLayout;
		else
			failures += " object array";
	}

	const auto objects = gObjects ? ObjectArrayDetection::SampleObjects(process, gObjects, config.objectArray, decryption) : std::vector<uint64_t>{};

	if (config.detectNamePool)
	{
		const int nameOffset = ObjectNameOffset(config);

		auto nameLayout = config.namePool;
		std::vector<int> validatedStrides;

		if (!gNames)
		{
			failures += failures.empty() ? " name pool" : " and name pool";
		}
		else if (NamePoolDetection::DetectNamePool(process, gNames, nameLayout, validatedStrides))
		{
			NamePoolDetection::RefineNamePool(process, gNames, nameLayout, validatedStrides, NamePoolDetection::ReadComparisonIndices(process, objects, nameOffset));
		}
		else if (!NamePoolDetection::DetectLegacyNames(process, gNames, nameLayout))
		{
			failures += failures.empty() ? " name pool" : " and name pool";
		}

		config.namePool = nameLayout;

		NameFlagsDetection::DetectNameFlags(process, objects, nameOffset, config);
	}

	if (!failures.empty())
		return std::unexpected(std::format("Couldn't detect the{} layout. Set it in the engine config and turn its AutoDetect off.", failures));

	const auto summary = DescribeLayouts(config);

	Logger::Log(LogLevel::Info, "DETECTION", "%s", summary.c_str());

	return summary;
}
