#pragma once

#include "Core/Code/CodeSearch.hpp"
#include "Core/System/Process.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <string>
#include <string_view>

namespace CodeReport
{
	using Labels = std::map<uint64_t, std::string>;

	[[nodiscard]] std::string Location(const Process& process, uint64_t address);

	[[nodiscard]] std::string Strings(const Process& process, const CodeSearch& search, std::string_view part, size_t limit, bool withReferences, const Labels& labels = {});

	[[nodiscard]] std::expected<std::string, std::string> Disassembly(const Process& process, const CodeSearch& search, uint64_t address, size_t count, const Labels& labels = {});

	[[nodiscard]] std::string References(const Process& process, const CodeSearch& search, uint64_t address, size_t limit, const Labels& labels = {});
}
