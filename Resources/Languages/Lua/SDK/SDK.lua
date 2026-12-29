-- Offsets, sizes and enum values of the game. Works with Lua 5.1 and newer and with LuaJIT.
--
--   local SDK = dofile("SDK.lua")
--   print(SDK.AActor.RootComponent)                 the offset of a member, members of base classes included
--   print(SDK.ENetRole.ROLE_Authority)              the number of an enum value
--   print(SDK.size("AActor"))                       the size of a type
--   print(SDK.field("AActor", "RootComponent")[2])  the type of a member; .bit and .count where they apply

local folder = (debug.getinfo(1, "S").source:match("^@(.*[/\\])") or "./")

local Types = dofile(folder .. "Unreal/Types.lua")

local SDK = { types = Types, field = Types.field }

function SDK.size(name)
    local struct = Types.structs[name]

    return struct and struct.size
end

local function lookup(name)
    if Types.enums[name] then
        return Types.values(Types.enums[name])
    end

    if not Types.structs[name] then
        return nil
    end

    return setmetatable({}, {
        __index = function(members, member)
            local field = Types.field(name, member)
            local offset = field and field[1]

            rawset(members, member, offset)
            return offset
        end,
    })
end

return setmetatable(SDK, {
    __index = function(_, name)
        local found = lookup(name)

        rawset(SDK, name, found)
        return found
    end,
})
