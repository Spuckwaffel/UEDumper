#include "Core/Code/CodeReport.hpp"

#include <algorithm>
#include <format>
#include <vector>

namespace
{
	constexpr size_t maximumFunctionInstructions = 2000;

	std::string LabelFor(const CodeReport::Labels& labels, const uint64_t address)
	{
		const auto label = labels.find(address);

		return label == labels.end() ? std::string() : " " + label->second;
	}

	std::string DescribeReference(const Process& process, const CodeSearch::Reference& reference, const CodeReport::Labels& labels)
	{
		if (reference.kind == CodeSearch::ReferenceKind::Data)
			return std::format("  {} data: pointer to it\n", CodeReport::Location(process, reference.address));

		const auto function = reference.function ? std::format("function {}{}", CodeReport::Location(process, *reference.function), LabelFor(labels, *reference.function)) : std::string("function unknown");

		return std::format("  {} {}  ({})\n", CodeReport::Location(process, reference.address), reference.text, function);
	}
}

namespace CodeReport
{
	std::string Location(const Process& process, const uint64_t address)
	{
		if (!process.IsInsideMainModule(address))
			return std::format("0x{:X}", address);

		return std::format("0x{:X} (+0x{:X})", address, address - process.MainModule().baseAddress);
	}

	std::string Strings(const Process& process, const CodeSearch& search, const std::string_view part, const size_t limit, const bool withReferences, const Labels& labels)
	{
		const auto strings = search.FindStrings(part, limit);

		if (strings.empty())
			return std::format("No string in the main module contains \"{}\".\n", part);

		std::vector<CodeSearch::Reference> references;

		if (withReferences)
		{
			std::vector<uint64_t> targets;

			for (const auto& string : strings)
				targets.push_back(string.address);

			references = search.FindReferences(std::move(targets), strings.size() * 20);
		}

		std::string text;

		for (const auto& string : strings)
		{
			text += std::format("{} {}\"{}\"\n", Location(process, string.address), string.wide ? "UTF-16 " : "", string.text);

			for (const auto& reference : references)
			{
				if (reference.target == string.address)
					text += DescribeReference(process, reference, labels);
			}
		}

		if (strings.size() >= limit)
			text += std::format("Stopped after {} strings.\n", limit);

		return text;
	}

	std::expected<std::string, std::string> Disassembly(const Process& process, const CodeSearch& search, const uint64_t address, const size_t count, const Labels& labels)
	{
		const auto function = search.FunctionAt(address);
		const bool wholeFunction = count == 0;

		if (wholeFunction && !function)
			return std::unexpected(std::format("No function is known at 0x{:X}. Pass a number of instructions instead.", address));

		const uint64_t start = wholeFunction ? function->start : address;
		const auto instructions = search.Disassemble(start, wholeFunction ? maximumFunctionInstructions : count);

		if (!instructions)
			return std::unexpected(instructions.error());

		std::string text;

		if (function)
			text += std::format("Function {} - {}{}\n", Location(process, function->start), Location(process, function->end), LabelFor(labels, function->start));

		for (const auto& instruction : *instructions)
		{
			if (wholeFunction && instruction.address >= function->end)
				break;

			std::string comment;

			if (instruction.target)
			{
				comment = "  ; " + Location(process, *instruction.target) + LabelFor(labels, *instruction.target);

				if (const auto string = search.StringAt(*instruction.target))
					comment += std::format(" {}\"{}\"", string->wide ? "UTF-16 " : "", string->text);
			}

			text += std::format("{:X}  {:<30} {}{}\n", instruction.address, instruction.bytes, instruction.text, comment);
		}

		return text;
	}

	std::string References(const Process& process, const CodeSearch& search, const uint64_t address, const size_t limit, const Labels& labels)
	{
		const auto references = search.FindReferences({ address }, limit);

		if (references.empty())
			return std::format("Nothing in the main module uses {}.\n", Location(process, address));

		std::string text = std::format("{} references to {}{}{}:\n", references.size(), Location(process, address), LabelFor(labels, address), references.size() >= limit ? " (more exist)" : "");

		for (const auto& reference : references)
			text += DescribeReference(process, reference, labels);

		return text;
	}
}
