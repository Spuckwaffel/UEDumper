#include "Script/ProcessBindings.hpp"

#include "Core/Base/TextHelpers.hpp"
#include "Core/System/PatternScanner.hpp"

#include <sol/sol.hpp>

#include <algorithm>
#include <bit>
#include <format>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	constexpr size_t maximumReadLength = 1 << 20;
	constexpr size_t maximumBlockLength = 256 << 20;

	sol::table ModuleTable(sol::state_view lua, const Module& module)
	{
		return lua.create_table_with("Name", module.name, "Path", module.path, "Base", module.baseAddress, "Size", module.size);
	}

	template <std::unsigned_integral T>
	int64_t Rotate(const int64_t value, const int count)
	{
		return static_cast<int64_t>(std::rotl(static_cast<T>(value), count));
	}

	template <std::unsigned_integral T>
	int64_t ByteSwap(const int64_t value)
	{
		return static_cast<int64_t>(std::byteswap(static_cast<T>(value)));
	}

	std::pair<uint64_t, uint64_t> CarrylessMultiply(const uint64_t left, const uint64_t right)
	{
		uint64_t low = 0;
		uint64_t high = 0;

		for (int bit = 0; bit < 64; bit++)
		{
			if (!((right >> bit) & 1))
				continue;

			low ^= left << bit;

			if (bit)
				high ^= left >> (64 - bit);
		}

		return { low, high };
	}

	std::string ShuffleBytes(const std::string& data, const std::string& control)
	{
		std::string shuffled(control.size(), '\0');

		for (size_t index = 0; index < control.size(); index++)
		{
			const auto selector = static_cast<uint8_t>(control[index]);
			const size_t sourceIndex = selector & 0x0F;

			if (!(selector & 0x80) && sourceIndex < data.size())
				shuffled[index] = data[sourceIndex];
		}

		return shuffled;
	}

	void RegisterBits(sol::state& lua)
	{
		auto bitsTable = lua.create_named_table("Bits");

		bitsTable.set_function("Rol8", [](const int64_t value, const int count) { return Rotate<uint8_t>(value, count); });
		bitsTable.set_function("Rol16", [](const int64_t value, const int count) { return Rotate<uint16_t>(value, count); });
		bitsTable.set_function("Rol32", [](const int64_t value, const int count) { return Rotate<uint32_t>(value, count); });
		bitsTable.set_function("Rol64", [](const int64_t value, const int count) { return Rotate<uint64_t>(value, count); });
		bitsTable.set_function("Ror8", [](const int64_t value, const int count) { return Rotate<uint8_t>(value, -count); });
		bitsTable.set_function("Ror16", [](const int64_t value, const int count) { return Rotate<uint16_t>(value, -count); });
		bitsTable.set_function("Ror32", [](const int64_t value, const int count) { return Rotate<uint32_t>(value, -count); });
		bitsTable.set_function("Ror64", [](const int64_t value, const int count) { return Rotate<uint64_t>(value, -count); });

		bitsTable.set_function("Bswap16", [](const int64_t value) { return ByteSwap<uint16_t>(value); });
		bitsTable.set_function("Bswap32", [](const int64_t value) { return ByteSwap<uint32_t>(value); });
		bitsTable.set_function("Bswap64", [](const int64_t value) { return ByteSwap<uint64_t>(value); });

		bitsTable.set_function("Clmul", [](const int64_t left, const int64_t right) { return static_cast<int64_t>(CarrylessMultiply(static_cast<uint64_t>(left), static_cast<uint64_t>(right)).first); });

		bitsTable.set_function("ClmulHigh", [](const int64_t left, const int64_t right) { return static_cast<int64_t>(CarrylessMultiply(static_cast<uint64_t>(left), static_cast<uint64_t>(right)).second); });

		bitsTable.set_function("Pshufb", &ShuffleBytes);
	}

	using AttachedProcess = std::function<const Process&()>;

	template <typename T>
	void BindValueAccess(sol::table& processTable, const std::string& typeName, const AttachedProcess& attachedProcess)
	{
		processTable.set_function("Read" + typeName, [attachedProcess](const uint64_t address) { return attachedProcess().Read<T>(address); });

		processTable.set_function("Write" + typeName, [attachedProcess](const uint64_t address, const T value) { return attachedProcess().Write(address, value); });
	}
}

void ProcessBindings::Register(sol::state& lua, const ScriptEngine::ProcessProvider& processProvider)
{
	lua.set_function("Hex", [](const uint64_t value, const sol::optional<int> width) { return std::format("0x{:0{}X}", value, width.value_or(0)); });

	RegisterBits(lua);

	const AttachedProcess attachedProcess = [processProvider]() -> const Process&
	{
		const Process* process = processProvider ? processProvider() : nullptr;

		if (!process)
			throw std::runtime_error("no process is attached");

		return *process;
	};

	auto processTable = lua.create_named_table("Process");

	processTable.set_function("IsAttached", [processProvider]() { return processProvider && processProvider() != nullptr; });

	processTable.set_function("Id", [attachedProcess]() { return attachedProcess().Id(); });
	processTable.set_function("Name", [attachedProcess]() { return attachedProcess().Name(); });
	processTable.set_function("Base", [attachedProcess]() { return attachedProcess().MainModule().baseAddress; });

	processTable.set_function("MainModule", [attachedProcess](sol::this_state state) { return ModuleTable(state, attachedProcess().MainModule()); });

	processTable.set_function("Modules", [attachedProcess](sol::this_state state)
	{
		sol::state_view lua(state);
		auto modules = lua.create_table();

		for (const auto& module : attachedProcess().Modules())
			modules.add(ModuleTable(lua, module));

		return modules;
	});

	processTable.set_function("Regions", [attachedProcess](sol::this_state state)
	{
		sol::state_view lua(state);
		auto regions = lua.create_table();

		for (const auto& region : attachedProcess().Regions())
		{
			regions.add(lua.create_table_with("Base", static_cast<int64_t>(region.baseAddress), "Size", static_cast<int64_t>(region.size), "Protection", region.protection, "Path", region.path));
		}

		return regions;
	});

	processTable.set_function("FindModule", [attachedProcess](sol::this_state state, const std::string& name) -> sol::object
	{
		const auto module = attachedProcess().FindModule(name);

		return module ? sol::object(ModuleTable(state, *module)) : sol::object(sol::lua_nil);
	});

	BindValueAccess<uint8_t>(processTable, "U8", attachedProcess);
	BindValueAccess<uint16_t>(processTable, "U16", attachedProcess);
	BindValueAccess<uint32_t>(processTable, "U32", attachedProcess);
	BindValueAccess<int64_t>(processTable, "U64", attachedProcess);
	BindValueAccess<int8_t>(processTable, "I8", attachedProcess);
	BindValueAccess<int16_t>(processTable, "I16", attachedProcess);
	BindValueAccess<int32_t>(processTable, "I32", attachedProcess);
	BindValueAccess<int64_t>(processTable, "I64", attachedProcess);
	BindValueAccess<float>(processTable, "Float", attachedProcess);
	BindValueAccess<double>(processTable, "Double", attachedProcess);
	BindValueAccess<int64_t>(processTable, "Pointer", attachedProcess);

	processTable.set_function("FindPattern", [attachedProcess](sol::this_state state, const std::string& signature, const sol::optional<uint64_t> start, const sol::optional<uint64_t> size)
	{
		const auto pattern = BytePattern::Parse(signature);
		if (!pattern)
			throw std::runtime_error("\"" + signature + "\" isn't a valid byte signature");

		sol::state_view lua(state);
		auto matches = lua.create_table();

		if (!start || !size)
		{
			for (const auto match : PatternScanner(attachedProcess()).FindAll(*pattern))
				matches.add(static_cast<int64_t>(match));

			return matches;
		}

		std::vector<uint8_t> bytes(std::min<uint64_t>(*size, maximumBlockLength));

		if (bytes.size() < pattern->Size() || !attachedProcess().Read(*start, bytes.data(), bytes.size()))
			return matches;

		for (size_t offset = 0; offset + pattern->Size() <= bytes.size(); offset++)
		{
			if (pattern->Matches(bytes.data() + offset))
				matches.add(static_cast<int64_t>(*start + offset));
		}

		return matches;
	});

	processTable.set_function("ReadBytes", [attachedProcess](const uint64_t address, const size_t count)
	{
		std::string bytes(std::min(count, maximumBlockLength), '\0');
		attachedProcess().Read(address, bytes.data(), bytes.size());

		return bytes;
	});

	processTable.set_function("ReadString", [attachedProcess](const uint64_t address, const sol::optional<size_t> maximumLength)
	{
		std::string text(std::min(maximumLength.value_or(256), maximumReadLength), '\0');
		attachedProcess().Read(address, text.data(), text.size());

		text.resize(std::char_traits<char>::length(text.c_str()));

		return text;
	});

	processTable.set_function("ReadWideString", [attachedProcess](const uint64_t address, const sol::optional<size_t> maximumLength)
	{
		std::u16string wideText(std::min(maximumLength.value_or(256), maximumReadLength), u'\0');
		attachedProcess().Read(address, wideText.data(), wideText.size() * sizeof(char16_t));

		wideText.resize(std::char_traits<char16_t>::length(wideText.c_str()));

		return TextHelpers::Utf16ToUtf8(wideText);
	});

	processTable.set_function("WriteBytes", [attachedProcess](const uint64_t address, const std::string& bytes) { return attachedProcess().Write(address, bytes.data(), bytes.size()); });
}
