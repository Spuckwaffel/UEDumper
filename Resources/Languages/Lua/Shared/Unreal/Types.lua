-- Loads the generated packages and answers questions about the types in them.

local Types = { structs = {}, enums = {} }

local folder = (debug.getinfo(1, "S").source:match("^@(.*[/\\])") or "./")

local function defineStruct(name, base, size, stride, path, fields, hooks, located)
    Types.structs[name] = { name = name, base = base, size = size, stride = stride, path = path, loadFields = fields, hooks = hooks, located = located }
end

local function defineEnum(name, storage, values)
    Types.enums[name] = { name = name, storage = storage, loadValues = values }
end

for _, package in ipairs(dofile(folder .. "Packages.lua")) do
    assert(loadfile(folder .. "Packages/" .. package .. ".lua"))(defineStruct, defineEnum)
end

-- The members of a struct, without those of its base.
function Types.fields(struct)
    if not struct.fields then
        struct.fields = struct.loadFields()
        struct.loadFields = nil
    end

    return struct.fields
end

-- The names and numbers of an enum.
function Types.values(enum)
    if not enum.values then
        enum.values = enum.loadValues()
        enum.loadValues = nil
    end

    return enum.values
end

-- A member of a struct or one of its bases: { offset, type, bit = ..., count = ... }.
function Types.field(name, member)
    local struct = Types.structs[name]

    while struct do
        local field = Types.fields(struct)[member]

        if field then
            return field
        end

        struct = struct.base and Types.structs[struct.base]
    end

    return nil
end

return Types
