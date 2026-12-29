#include "Script/GameBindings.hpp"

#include "Core/Base/EngineName.hpp"
#include "Core/Live/Containers.hpp"
#include "Core/Objects/UObject.hpp"
#include "Script/GameTypes.hpp"

#include <sol/sol.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace
{
	constexpr int maximumStringLength = 1 << 20;

	using GameContext = ScriptEngine::GameContext;
	using GameTypes::Encoding;

	struct LiveObject
	{
		uint64_t address = 0;
		const Reflection::Struct* type = nullptr;
		uint64_t generation = 0;
	};

	struct LiveStruct
	{
		uint64_t address = 0;
		const Reflection::Struct* type = nullptr;
		uint64_t generation = 0;
	};

	struct LiveArray
	{
		uint64_t address = 0;
		GameTypes::Field element;
		uint64_t generation = 0;
	};

	class GameAccess
	{
	public:
		explicit GameAccess(ScriptEngine::GameProvider provider) : provider(std::move(provider)) {}

		[[nodiscard]] GameContext Current() const
		{
			const auto context = provider ? provider() : GameContext{};

			if (!context.engine || !context.database)
				throw std::runtime_error("no game is dumped yet");

			return context;
		}

		[[nodiscard]] GameContext For(const uint64_t generation) const
		{
			const auto context = Current();

			if (context.generation != generation)
				throw std::runtime_error("this value comes from an earlier dump");

			return context;
		}

	private:
		ScriptEngine::GameProvider provider;
	};

	using Access = std::shared_ptr<const GameAccess>;

	int64_t ReadInteger(const Process& process, const uint64_t address, const int size, const bool isSigned)
	{
		const int byteCount = std::clamp(size, 1, 8);

		uint64_t raw = 0;
		process.Read(address, &raw, static_cast<size_t>(byteCount));

		if (!isSigned || byteCount == 8)
			return static_cast<int64_t>(raw);

		const int shift = 64 - byteCount * 8;

		return static_cast<int64_t>(raw << shift) >> shift;
	}

	bool IsSignedEnum(const Reflection::Database& database, const GameTypes::Field& field)
	{
		const auto* enumeration = GameTypes::FindEnum(database, field.type->name);

		return enumeration && enumeration->type.starts_with("int");
	}

	std::string ReadString(const Process& process, const uint64_t address)
	{
		const auto header = Live::ReadArrayHeader(process, address);
		if (!header || header->count <= 0)
			return {};

		std::vector<std::byte> bytes(static_cast<size_t>(std::min(header->count, maximumStringLength)) * sizeof(char16_t));
		process.Read(header->data, bytes.data(), bytes.size());

		return Live::DecodeUtf16(bytes);
	}

	bool RequireBoolean(const sol::object& value, const std::string& description)
	{
		if (value.get_type() != sol::type::boolean)
			throw std::runtime_error(description + " needs true or false");

		return value.as<bool>();
	}

	double RequireNumber(const sol::object& value, const std::string& description)
	{
		if (value.get_type() != sol::type::number)
			throw std::runtime_error(description + " needs a number");

		return value.as<double>();
	}

	int64_t RequireInteger(const sol::object& value, const std::string& description)
	{
		if (value.get_type() != sol::type::number)
			throw std::runtime_error(description + " needs an integer");

		lua_State* luaState = value.lua_state();
		value.push(luaState);

		int isInteger = 0;
		const auto integer = lua_tointegerx(luaState, -1, &isInteger);

		lua_pop(luaState, 1);

		if (!isInteger)
			throw std::runtime_error(description + " needs an integer");

		return integer;
	}

	const Reflection::Struct* RequireClass(const Reflection::Database& database, const std::string& className)
	{
		const auto* structure = GameTypes::FindStruct(database, className);

		if (!structure || !structure->isClass)
			throw std::runtime_error(className + " isn't a class in the dump");

		return structure;
	}

	sol::object ReadValue(sol::state_view lua, const GameContext& context, const uint64_t address, const GameTypes::Field& field)
	{
		const auto& process = context.engine->GetProcess();

		switch (field.encoding)
		{
		case Encoding::Boolean: return sol::make_object(lua, process.Read<uint8_t>(address) != 0);
		case Encoding::Bit: return sol::make_object(lua, ((process.Read<uint8_t>(address) >> field.bitOffset) & 1) != 0);
		case Encoding::Signed: return sol::make_object(lua, ReadInteger(process, address, field.size, true));
		case Encoding::Unsigned: return sol::make_object(lua, ReadInteger(process, address, field.size, false));
		case Encoding::Enum: return sol::make_object(lua, ReadInteger(process, address, field.size, IsSignedEnum(*context.database, field)));
		case Encoding::Float: return sol::make_object(lua, static_cast<double>(process.Read<float>(address)));
		case Encoding::Double: return sol::make_object(lua, process.Read<double>(address));
		case Encoding::String: return sol::make_object(lua, ReadString(process, address));
		case Encoding::Name: return sol::make_object(lua, context.engine->Names().ToString(context.engine->ReadName(address)));
		case Encoding::Struct: return sol::make_object(lua, LiveStruct{ address, field.structure, context.generation });

		case Encoding::Object:
		{
			const auto pointer = process.Read<uint64_t>(address);
			if (!pointer)
				return sol::make_object(lua, sol::lua_nil);

			return sol::make_object(lua, LiveObject{ pointer, field.structure, context.generation });
		}

		case Encoding::Array:
		{
			auto element = GameTypes::ArrayElement(*context.database, field);
			if (!element)
				throw std::runtime_error(element.error());

			return sol::make_object(lua, LiveArray{ address, *element, context.generation });
		}
		}

		return sol::make_object(lua, sol::lua_nil);
	}

	void WriteValue(const GameContext& context, const uint64_t address, const GameTypes::Field& field, const sol::object& value, const std::string& description)
	{
		const auto& process = context.engine->GetProcess();

		switch (field.encoding)
		{
		case Encoding::Boolean: process.Write<uint8_t>(address, RequireBoolean(value, description) ? 1 : 0); return;
		case Encoding::Float: process.Write(address, static_cast<float>(RequireNumber(value, description))); return;
		case Encoding::Double: process.Write(address, RequireNumber(value, description)); return;

		case Encoding::Bit:
		{
			const auto mask = static_cast<uint8_t>(1 << field.bitOffset);
			const auto byte = process.Read<uint8_t>(address);

			process.Write<uint8_t>(address, RequireBoolean(value, description) ? byte | mask : byte & ~mask);
			return;
		}

		case Encoding::Signed:
		case Encoding::Unsigned:
		case Encoding::Enum:
		{
			const auto integer = RequireInteger(value, description);

			process.Write(address, &integer, static_cast<size_t>(std::clamp(field.size, 1, 8)));
			return;
		}

		case Encoding::Object:
		{
			uint64_t pointer = 0;

			if (value.is<LiveObject>())
			{
				const auto& object = value.as<const LiveObject&>();

				if (object.generation != context.generation)
					throw std::runtime_error("this value comes from an earlier dump");

				if (!GameTypes::Inherits(*object.type, *field.structure))
					throw std::runtime_error(std::format("{} needs {}, not {}", description, GameTypes::CppName(*field.structure), GameTypes::CppName(*object.type)));

				pointer = object.address;
			}
			else if (value.get_type() != sol::type::lua_nil)
				throw std::runtime_error(description + " needs an object or nil");

			process.Write(address, pointer);
			return;
		}

		default: throw std::runtime_error(description + " can't be assigned in scripts");
		}
	}

	sol::object ReadMember(sol::state_view lua, const Access& access, const uint64_t address, const Reflection::Struct& type, const uint64_t generation, const std::string& key)
	{
		const auto context = access->For(generation);

		auto member = GameTypes::FindMember(*context.database, type, key);
		if (!member)
			throw std::runtime_error(member.error());

		return ReadValue(lua, context, address + member->member->offset, member->field);
	}

	void WriteMember(const Access& access, const uint64_t address, const Reflection::Struct& type, const uint64_t generation, const std::string& key, const sol::object& value)
	{
		const auto context = access->For(generation);

		auto member = GameTypes::FindMember(*context.database, type, key);
		if (!member)
			throw std::runtime_error(member.error());

		WriteValue(context, address + member->member->offset, member->field, value, GameTypes::CppName(*member->owner) + "." + key);
	}

	int32_t ArrayCount(const GameContext& context, const LiveArray& array)
	{
		const auto header = Live::ReadArrayHeader(context.engine->GetProcess(), array.address);

		return header ? header->count : 0;
	}

	sol::object ArrayElementAt(sol::state_view lua, const GameContext& context, const LiveArray& array, const int64_t index)
	{
		const auto header = Live::ReadArrayHeader(context.engine->GetProcess(), array.address);
		const int64_t count = header ? header->count : 0;

		if (index < 1 || index > count)
			throw std::runtime_error(std::format("index {} is outside the array (1 to {})", index, count));

		const uint64_t elementAddress = header->data + static_cast<uint64_t>(index - 1) * static_cast<uint64_t>(array.element.size);

		return ReadValue(lua, context, elementAddress, array.element);
	}

	void RegisterObject(sol::state& lua, const Access& access)
	{
		lua.new_usertype<LiveObject>("GameObject", sol::no_constructor, "GetName", [access](const LiveObject& object) { return UObject(access->For(object.generation).engine, object.address).NameString(); }, "GetPathName",
			[access](const LiveObject& object) { return UObject(access->For(object.generation).engine, object.address).PathName(); }, "IsA",
			[access](const LiveObject& object, const std::string& className)
		{
			const auto context = access->For(object.generation);
			const auto* structure = RequireClass(*context.database, className);

			return UObject(context.engine, object.address).IsA(GameTypes::ClassName(*structure));
		}, "Cast",
			[access](sol::this_state state, const LiveObject& object, const std::string& className)
		{
			const auto context = access->For(object.generation);
			const auto* structure = RequireClass(*context.database, className);

			if (!UObject(context.engine, object.address).IsA(GameTypes::ClassName(*structure)))
				return sol::make_object(state, sol::lua_nil);

			return sol::make_object(state, LiveObject{ object.address, structure, object.generation });
		}, "As",
			[access](const LiveObject& object, const std::string& className)
		{
			const auto context = access->For(object.generation);

			return LiveObject{ object.address, RequireClass(*context.database, className), object.generation };
		}, "Address", [](const LiveObject& object) { return object.address; }, sol::meta_function::index, [access](sol::this_state state, const LiveObject& object, const std::string& key)
		{ return ReadMember(state, access, object.address, *object.type, object.generation, key); }, sol::meta_function::new_index, [access](const LiveObject& object, const std::string& key, const sol::object& value)
		{ WriteMember(access, object.address, *object.type, object.generation, key, value); }, sol::meta_function::equal_to, [](const LiveObject& left, const LiveObject& right) { return left.address == right.address; },
			sol::meta_function::to_string, [](const LiveObject& object) { return std::format("{} 0x{:X}", GameTypes::CppName(*object.type), object.address); });
	}

	void RegisterStruct(sol::state& lua, const Access& access)
	{
		lua.new_usertype<LiveStruct>("GameStruct", sol::no_constructor, "Address", [](const LiveStruct& structure) { return structure.address; }, sol::meta_function::index,
			[access](sol::this_state state, const LiveStruct& structure, const std::string& key) { return ReadMember(state, access, structure.address, *structure.type, structure.generation, key); }, sol::meta_function::new_index,
			[access](const LiveStruct& structure, const std::string& key, const sol::object& value) { WriteMember(access, structure.address, *structure.type, structure.generation, key, value); }, sol::meta_function::to_string,
			[](const LiveStruct& structure) { return std::format("{} 0x{:X}", GameTypes::CppName(*structure.type), structure.address); });
	}

	void RegisterArray(sol::state& lua, const Access& access)
	{
		lua.new_usertype<LiveArray>("GameArray", sol::no_constructor, sol::meta_function::length, [access](const LiveArray& array) { return ArrayCount(access->For(array.generation), array); }, sol::meta_function::index,
			[access](sol::this_state state, const LiveArray& array, const int64_t index) { return ArrayElementAt(state, access->For(array.generation), array, index); }, sol::meta_function::new_index,
			[](const LiveArray&, const sol::object&, const sol::object&) { throw std::runtime_error("array elements can't be assigned in scripts"); });

		sol::protected_function originalIpairs = lua["ipairs"];

		lua.set_function("ipairs", [access, originalIpairs](sol::this_state state, const sol::object& value) -> std::tuple<sol::object, sol::object, sol::object>
		{
			if (!value.is<LiveArray>())
			{
				auto result = originalIpairs(value);

				if (!result.valid())
				{
					const sol::error error = result;
					throw std::runtime_error(error.what());
				}

				return { result.get<sol::object>(0), result.get<sol::object>(1), result.get<sol::object>(2) };
			}

			const auto next = [access](sol::this_state nextState, const LiveArray& array, const int64_t index) -> std::tuple<sol::object, sol::object>
			{
				const auto context = access->For(array.generation);

				if (index + 1 > ArrayCount(context, array))
					return { sol::make_object(nextState, sol::lua_nil), sol::make_object(nextState, sol::lua_nil) };

				return { sol::make_object(nextState, index + 1), ArrayElementAt(nextState, context, array, index + 1) };
			};

			return { sol::make_object(state, next), value, sol::make_object(state, int64_t{ 0 }) };
		});
	}

	void RegisterGlobals(sol::state& lua, const Access& access)
	{
		lua.set_function("GetWorld", [access](sol::this_state state)
		{
			const auto context = access->Current();
			const auto& process = context.engine->GetProcess();

			const auto* worldClass = GameTypes::FindStruct(*context.database, "UWorld");
			if (!worldClass)
				throw std::runtime_error("UWorld isn't in the dump");

			const auto* gWorldOffset = context.engine->Config().FindOffset("GWorld");
			const auto gWorldAddress = gWorldOffset ? Engine::ResolveOffset(process, *gWorldOffset) : std::nullopt;
			if (!gWorldAddress)
				throw std::runtime_error("GWorld isn't set in the engine config");

			const uint64_t gWorld = *gWorldAddress;
			const auto world = context.engine->Decrypt(DecryptionPoint::GWorld, process.Read<uint64_t>(gWorld), gWorld);
			if (!world)
				return sol::make_object(state, sol::lua_nil);

			return sol::make_object(state, LiveObject{ world, worldClass, context.generation });
		});

		lua.set_function("FindObject", [access](sol::this_state state, const std::string& pathName, const sol::optional<std::string> className)
		{
			const auto context = access->Current();
			const auto* structure = RequireClass(*context.database, className.value_or("UObject"));

			const auto nameStart = pathName.find_last_of('.');
			const auto objectName = nameStart == std::string::npos ? pathName : pathName.substr(nameStart + 1);

			context.engine->RefreshObjects();

			const auto& objects = context.engine->Objects();

			for (int32_t index = 0; index < objects.Count(); index++)
			{
				const UObject object(context.engine, objects.ObjectAddress(index));

				if (!object || !EngineName::Equals(object.NameString(), objectName) || !EngineName::Equals(object.PathName(), pathName))
					continue;

				if (!object.IsA(GameTypes::ClassName(*structure)))
					return sol::make_object(state, sol::lua_nil);

				return sol::make_object(state, LiveObject{ object.Address(), structure, context.generation });
			}

			return sol::make_object(state, sol::lua_nil);
		});

		sol::table globalsMetatable = lua.create_table();

		globalsMetatable[sol::meta_function::index] = [access](sol::this_state state, const sol::table&, const sol::object& key) -> sol::object
		{
			if (!key.is<std::string>())
				return sol::make_object(state, sol::lua_nil);

			const auto context = access->Current();
			const auto* enumeration = GameTypes::FindEnum(*context.database, key.as<std::string>());

			if (!enumeration)
				return sol::make_object(state, sol::lua_nil);

			sol::state_view lua(state);

			sol::table values = lua.create_table();
			sol::table valuesMetatable = lua.create_table();

			valuesMetatable[sol::meta_function::index] = [enumeration](const sol::table&, const std::string& valueName)
			{
				const auto value = GameTypes::EnumValue(*enumeration, valueName);
				if (!value)
					throw std::runtime_error(std::format("{} has no value {}", enumeration->cppName, valueName));

				return *value;
			};

			values[sol::metatable_key] = valuesMetatable;

			return values;
		};

		lua.globals()[sol::metatable_key] = globalsMetatable;
	}
}

void GameBindings::Register(sol::state& lua, ScriptEngine::GameProvider gameProvider)
{
	const auto access = std::make_shared<const GameAccess>(std::move(gameProvider));

	RegisterObject(lua, access);
	RegisterStruct(lua, access);
	RegisterArray(lua, access);
	RegisterGlobals(lua, access);
}
