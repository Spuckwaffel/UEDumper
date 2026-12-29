#include "Core/Base/TextHelpers.hpp"
#include "Core/Detection/VersionDetection.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	constexpr uint64_t chunkSize = 0x1000000;
	constexpr uint64_t chunkOverlap = 0x100;
	constexpr size_t maximumVersionLength = 8;

	constexpr std::array<std::string_view, 8> branchPrefixes{
		"++UE4+Release-",
		"++UE5+Release-",
		"++UE6+Release-",
		"++depot+UE4-Releases+",
		"++UE4+",
		"++UE5+",
		"++UE6+",
		"++unreal+",
	};

	constexpr std::array<std::string_view, 3> stockBranches{ "UE4", "UE5", "UE6" };
	constexpr std::array<std::string_view, 3> unstampedBuildVersions{ "UE4-CL-", "UE5-CL-", "UE6-CL-" };

	constexpr uint64_t sessionFieldStride = 0x80;

	std::string WidePattern(const std::string_view text)
	{
		std::string pattern;

		for (const char character : text)
		{
			pattern += character;
			pattern += '\0';
		}

		return pattern;
	}

	std::string ReadVersionText(const std::string_view bytes, const size_t start, const size_t stride)
	{
		std::string version;

		for (size_t position = start; position < bytes.size() && version.size() < maximumVersionLength; position += stride)
		{
			const char character = bytes[position];

			if (!std::isdigit(static_cast<unsigned char>(character)) && character != '.')
				break;

			version += character;
		}

		const auto separator = version.find('.');
		if (separator == std::string::npos)
			return {};

		const auto patchSeparator = version.find('.', separator + 1);

		return version.substr(0, patchSeparator);
	}

	std::optional<std::string> FindBranchVersion(const std::string_view bytes)
	{
		for (const auto prefix : branchPrefixes)
		{
			const auto widePrefix = WidePattern(prefix);

			for (const auto& [pattern, stride] : { std::pair(std::string(prefix), size_t{ 1 }), std::pair(widePrefix, size_t{ 2 }) })
			{
				const std::boyer_moore_horspool_searcher searcher(pattern.begin(), pattern.end());

				for (auto found = std::search(bytes.begin(), bytes.end(), searcher); found != bytes.end(); found = std::search(found + 1, bytes.end(), searcher))
				{
					const auto start = static_cast<size_t>(found - bytes.begin()) + pattern.size();
					auto version = ReadVersionText(bytes, start, stride);

					if (!version.empty())
						return version;
				}
			}
		}

		return std::nullopt;
	}

	class VersionStringReader
	{
	public:
		VersionStringReader(const std::string_view bytes, const size_t stride) : m_Bytes(bytes), m_Stride(stride) {}

		[[nodiscard]] char At(const size_t position) const
		{
			if (position + m_Stride > m_Bytes.size())
				return '\0';

			if (m_Stride == 2 && m_Bytes[position + 1] != '\0')
				return '\0';

			return m_Bytes[position];
		}

		[[nodiscard]] bool IsDigit(const size_t position) const { return std::isdigit(static_cast<unsigned char>(At(position))) != 0; }

		[[nodiscard]] bool Matches(const size_t position, const std::string_view text) const
		{
			for (size_t index = 0; index < text.size(); index++)
			{
				if (At(position + index * m_Stride) != text[index])
					return false;
			}

			return true;
		}

		[[nodiscard]] size_t SkipDigits(size_t position) const
		{
			while (IsDigit(position))
				position += m_Stride;

			return position;
		}

		[[nodiscard]] bool EndsWord(const size_t position) const
		{
			const char character = At(position);

			return !std::isalnum(static_cast<unsigned char>(character)) && character != '_';
		}

		[[nodiscard]] bool RepeatsAsSessionField(const size_t start) const
		{
			size_t end = start;

			while (end < m_Bytes.size() && At(end) != '\0')
				end += m_Stride;

			const size_t length = end - start;

			if (length == 0 || length >= sessionFieldStride || end + m_Stride + sessionFieldStride > m_Bytes.size())
				return false;

			return m_Bytes.substr(start, length + m_Stride) == m_Bytes.substr(start + sessionFieldStride, length + m_Stride);
		}

		[[nodiscard]] size_t Stride() const { return m_Stride; }

	private:
		std::string_view m_Bytes;
		size_t m_Stride;
	};

	bool IsEngineVersionTail(const VersionStringReader& reader, const size_t versionStart, const size_t tail)
	{
		const size_t stride = reader.Stride();

		if (reader.Matches(tail, "++"))
			return true;

		for (const auto buildVersion : unstampedBuildVersions)
		{
			if (reader.Matches(tail, buildVersion))
				return true;
		}

		const size_t changelistEnd = reader.SkipDigits(tail);

		if (changelistEnd == tail || !reader.Matches(changelistEnd, "+"))
			return false;

		const size_t branch = changelistEnd + stride;

		if (reader.Matches(branch, "++"))
			return true;

		for (const auto stockBranch : stockBranches)
		{
			if (reader.Matches(branch, stockBranch) && reader.EndsWord(branch + stockBranch.size() * stride))
				return true;
		}

		return stride == 2 && reader.RepeatsAsSessionField(versionStart);
	}

	std::optional<std::string> FindFullVersion(const std::string_view bytes)
	{
		for (const size_t stride : { size_t{ 1 }, size_t{ 2 } })
		{
			const VersionStringReader reader(bytes, stride);

			for (size_t separator = bytes.find('-'); separator != std::string_view::npos; separator = bytes.find('-', separator + 1))
			{
				if (separator < stride || reader.At(separator) != '-' || !reader.IsDigit(separator - stride))
					continue;

				size_t position = separator;

				while (position >= stride && (reader.IsDigit(position - stride) || reader.At(position - stride) == '.'))
					position -= stride;

				std::string version;

				for (size_t character = position; character < separator; character += stride)
					version += bytes[character];

				const bool knownMajor = version.starts_with("4.") || version.starts_with("5.") || version.starts_with("6.");

				if (!knownMajor || std::ranges::count(version, '.') != 2 || version.contains("..") || version.ends_with('.'))
					continue;

				if (!IsEngineVersionTail(reader, position, separator + stride))
					continue;

				return version.substr(0, version.find('.', 2));
			}
		}

		return std::nullopt;
	}

	std::optional<std::string> ReadBranchName(const Process& process, const uint64_t stringAddress)
	{
		constexpr int32_t minimumLength = 4;
		constexpr int32_t maximumLength = 128;

		const auto textAddress = process.Read<uint64_t>(stringAddress);
		const auto length = process.Read<int32_t>(stringAddress + 8);
		const auto capacity = process.Read<int32_t>(stringAddress + 12);

		if (!textAddress || length < minimumLength || length > maximumLength || capacity < length)
			return std::nullopt;

		std::vector<char16_t> characters(static_cast<size_t>(length));

		if (!process.Read(textAddress, characters.data(), characters.size() * sizeof(char16_t)) || characters.back() != 0)
			return std::nullopt;

		std::string name;

		for (const char16_t character : std::span(characters).first(characters.size() - 1))
		{
			if (character < 0x20 || character > 0x7E)
				return std::nullopt;

			name += static_cast<char>(character);
		}

		return name;
	}

	std::optional<EngineVersion> FindVersionNumbers(const Process& process, const std::vector<Module>& modules, const std::vector<MemoryRegion>& regions)
	{
		struct VersionNumbers
		{
			uint16_t major = 0;
			uint16_t minor = 0;
			uint16_t patch = 0;
		};

		constexpr uint16_t maximumPatch = 9;

		constexpr size_t alignment = 8;
		constexpr size_t branchOffset = 0x10;

		std::vector<uint8_t> buffer;

		for (const auto& module : modules)
		{
			for (const auto& region : regions)
			{
				const uint64_t regionStart = std::max(region.baseAddress, module.baseAddress);
				const uint64_t regionEnd = std::min(region.baseAddress + region.size, module.baseAddress + module.size);

				if (regionStart >= regionEnd || !region.protection.starts_with("rw"))
					continue;

				for (uint64_t chunkStart = regionStart; chunkStart < regionEnd; chunkStart += chunkSize)
				{
					buffer.resize(std::min(chunkSize, regionEnd - chunkStart));

					if (!process.Read(chunkStart, buffer.data(), buffer.size()))
						continue;

					for (size_t offset = 0; offset + sizeof(VersionNumbers) <= buffer.size(); offset += alignment)
					{
						VersionNumbers numbers;
						std::memcpy(&numbers, buffer.data() + offset, sizeof(numbers));

						if (numbers.major < 4 || numbers.major > 6 || numbers.patch > maximumPatch)
							continue;

						const auto version = ParseEngineVersion(std::format("{}.{}", numbers.major, numbers.minor));
						if (!version)
							continue;

						const auto branch = ReadBranchName(process, chunkStart + offset + branchOffset);
						if (!branch)
							continue;

						if (branch->starts_with("++") || std::ranges::contains(stockBranches, *branch))
							return version;
					}
				}
			}
		}

		return std::nullopt;
	}
}

std::expected<EngineVersion, std::string> VersionDetection::Run(const Process& process)
{
	std::vector<Module> modules{ process.MainModule() };

	for (const auto& gameModule : process.GameModules())
	{
		const auto lowercaseName = TextHelpers::Lowercase(gameModule.name);

		if (lowercaseName.contains("-buildsettings-") || lowercaseName.contains("-core-"))
			modules.push_back(gameModule);
	}

	const auto regions = process.Regions();

	std::vector<char> buffer;

	for (const auto& module : modules)
	{
		const uint64_t moduleEnd = module.baseAddress + module.size;

		for (const auto& region : regions)
		{
			const uint64_t regionStart = std::max(region.baseAddress, module.baseAddress);
			const uint64_t regionEnd = std::min(region.baseAddress + region.size, moduleEnd);

			const bool isData = region.protection.size() >= 3 && region.protection[0] == 'r' && region.protection[2] != 'x';

			if (regionStart >= regionEnd || !isData)
				continue;

			for (uint64_t chunkStart = regionStart; chunkStart < regionEnd; chunkStart += chunkSize)
			{
				const uint64_t chunkEnd = std::min(chunkStart + chunkSize + chunkOverlap, regionEnd);

				buffer.resize(chunkEnd - chunkStart);

				if (!process.Read(chunkStart, buffer.data(), buffer.size()))
					continue;

				const std::string_view bytes(buffer.data(), buffer.size());
				auto versionText = FindBranchVersion(bytes);

				if (!versionText)
					versionText = FindFullVersion(bytes);

				if (!versionText)
					continue;

				const auto version = ParseEngineVersion(*versionText);

				if (!version)
					return std::unexpected(std::format("The game is built with Unreal Engine {}, which isn't supported (4.0 to 6.0). Pick the closest version in the engine config.", *versionText));

				return *version;
			}
		}
	}

	if (const auto version = FindVersionNumbers(process, modules, regions))
		return *version;

	return std::unexpected(
		"The engine version wasn't found in the game (no \"++UE4+Release-\", \"++UE5+Release-\", \"++UE6+Release-\", \"++depot+UE4-Releases+\" or \"++UE4+4.x\" branch string, and no \"X.Y.Z-CL+UE5\", \"X.Y.Z-CL+++Branch\", \"X.Y.Z-UE5-CL-N\" or crash session engine version).");
}
