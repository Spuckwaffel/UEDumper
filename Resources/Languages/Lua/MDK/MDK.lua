-- Reads the game from another process. Needs LuaJIT.
--
--   local MDK = dofile("MDK.lua")
--   assert(MDK.attach("Game.exe"))
--
--   local world = MDK.findWorld()
--   for _, actor in ipairs(world.PersistentLevel.Actors) do
--       if actor then print(actor:GetName(), actor.RootComponent) end
--   end
--
-- Objects read a member from the game each time it is used. Structs, arrays, maps and strings are copies.
-- A null object is nil, and false inside an array.

local ffi = require("ffi")
local bit = require("bit")

local folder = (debug.getinfo(1, "S").source:match("^@(.*[/\\])") or "./")

local Layout = dofile(folder .. "Unreal/Layout.lua")
local Memory = dofile(folder .. "Unreal/Memory.lua")
local Types = dofile(folder .. "Unreal/Types.lua")
local Decryption = assert(loadfile(folder .. "Unreal/Decryption.lua"))(Memory)

local MAXIMUM_ELEMENTS = 0x1000000
local MAXIMUM_NAME_LENGTH = 4095
local LEGACY_NAME_LENGTH = 1024
local LEGACY_ELEMENTS_PER_CHUNK = 0x4000
local MAXIMUM_DEPTH = 256
local INLINE_FLAG_WORDS = 4
local NAME_BUFFER_SIZE = 16

local MDK = { memory = Memory, types = Types, layout = Layout, decryption = Decryption }

local objectArray, objectList, namePool
local names = {}

local function readNumber(kind, address)
    local buffer = Memory.readBytes(address, ffi.sizeof(kind))

    return tonumber(ffi.cast(kind .. "*", buffer)[0])
end

local pointerKind = Layout.pointerSize == 4 and "uint32_t" or "uint64_t"

local function pointerAt(buffer, offset)
    return tonumber(ffi.cast(pointerKind .. "*", buffer + offset)[0])
end

local function readPointer(address)
    return pointerAt(Memory.readBytes(address, Layout.pointerSize), 0)
end

-- Decryption functions take and return uint64_t values, because a number can't hold all 64 bits.
local function decrypt(name, value, address)
    local hook = Decryption[name]

    return tonumber(hook and hook(ffi.cast("uint64_t", value), ffi.cast("uint64_t", address)) or value)
end

local function readEncrypted(name, address)
    return decrypt(name, ffi.cast(pointerKind .. "*", Memory.readBytes(address, Layout.pointerSize))[0], address)
end

local function decryptBytes(name, buffer, size, address)
    local value = ffi.new("uint64_t[1]")

    ffi.copy(value, buffer, size)
    value[0] = Decryption[name](value[0], ffi.cast("uint64_t", address))
    ffi.copy(buffer, value, size)
end

-- Calls back for every encrypted member inside a part of a type.
local function eachHook(typeName, start, size, callback)
    local struct = Decryption.Initialize and Types.structs[typeName] or nil

    while struct do
        for _, hook in ipairs(struct.hooks or {}) do
            if hook[1] >= start and hook[1] + hook[2] <= start + size then
                callback(hook)
            end
        end

        struct = struct.base and Types.structs[struct.base]
    end
end

local function hasHooks(typeName, start, size)
    local isEncrypted = false
    eachHook(typeName, start, size, function() isEncrypted = true end)

    return isEncrypted
end

-- Decrypts a part of an object that was read from object + start into the buffer.
local function decryptMembers(typeName, buffer, start, size, object)
    eachHook(typeName, start, size, function(hook)
        decryptBytes(hook[3], buffer + (hook[1] - start), hook[2], object + hook[1])
    end)
end

local function numberAt(kind, buffer, offset)
    return tonumber(ffi.cast(kind .. "*", buffer + offset)[0])
end

local function utf8(code)
    if code < 0x80 then
        return string.char(code)
    end

    if code < 0x800 then
        return string.char(0xC0 + math.floor(code / 0x40), 0x80 + code % 0x40)
    end

    if code < 0x10000 then
        return string.char(0xE0 + math.floor(code / 0x1000), 0x80 + math.floor(code / 0x40) % 0x40, 0x80 + code % 0x40)
    end

    return string.char(0xF0 + math.floor(code / 0x40000), 0x80 + math.floor(code / 0x1000) % 0x40, 0x80 + math.floor(code / 0x40) % 0x40, 0x80 + code % 0x40)
end

local function wideText(buffer, count)
    local characters = ffi.cast("uint16_t*", buffer)
    local parts, index = {}, 0

    while index < count and characters[index] ~= 0 do
        local code = characters[index]

        if code >= 0xD800 and code < 0xDC00 and index + 1 < count then
            index = index + 1
            code = 0x10000 + (code - 0xD800) * 0x400 + (characters[index] - 0xDC00)
        end

        parts[#parts + 1] = utf8(code)
        index = index + 1
    end

    return table.concat(parts)
end

local function narrowText(buffer, count)
    return ffi.string(buffer, count):match("^[^%z]*")
end

-- Names

local function decryptName(buffer, length, isWide, index)
    local kind = isWide and "uint16_t*" or "uint8_t*"
    local characters, size = ffi.cast(kind, buffer), length * (isWide and 2 or 1)

    if Decryption.FNameCharacter then
        for position = 0, length - 1 do
            local character = ffi.cast("uint64_t", characters[position])
            local mask = isWide and 0xFFFFULL or 0xFFULL

            characters[position] = tonumber(bit.band(Decryption.FNameCharacter(character, position + 0ULL, length + 0ULL, isWide), mask))
        end
    end

    if not Decryption.FNameEntry then
        return buffer, length
    end

    local text = Decryption.FNameEntry(ffi.string(buffer, size), index + 0ULL)
    local decrypted = ffi.new("uint8_t[?]", #text + 1)
    ffi.copy(decrypted, text, #text)

    return decrypted, isWide and math.floor(#text / 2) or #text
end

local function readPoolEntry(index)
    local block = readEncrypted("GNamesBlock", namePool + Layout.blocksOffset + Layout.pointerSize * bit.rshift(index, Layout.blockBits))
    local slot = bit.band(index, bit.lshift(1, Layout.blockBits) - 1)
    local entry = decrypt("GNamesEntryAddress", block ~= 0 and block + slot * Layout.entryStride + Layout.entryHeaderOffset or 0, index)

    if entry == 0 then
        return ""
    end

    local header = decrypt("FNameHeader", readNumber("uint16_t", entry), entry) % 0x10000
    local length = bit.rshift(header, Layout.lengthShift)

    if length == 0 or length > MAXIMUM_NAME_LENGTH then
        return ""
    end

    local isWide = header % 2 == 1
    local buffer = Memory.readBytes(entry + 2, length * (isWide and 2 or 1))

    buffer, length = decryptName(buffer, length, isWide, index)

    return isWide and wideText(buffer, length) or ffi.string(buffer, length)
end

local function offsetPoolEntry(poolPointerAddress, index)
    local poolBase = readEncrypted("GNamesBlock", poolPointerAddress)
    local poolSize = readNumber("uint32_t", poolPointerAddress + Layout.pointerSize)
    local offset = index

    if index < Layout.legacyHardcodedNames then
        offset = readNumber("uint32_t", namePool - 4 * Layout.legacyHardcodedNames + 4 * index)
    end

    if poolBase == 0 or offset == 0 or offset % 4 ~= 0 or offset > poolSize then
        return 0
    end

    return poolBase + offset
end

local function readLegacyEntry(index)
    local array = namePool + Layout.legacyChunksOffset
    local entry

    if Layout.namePoolKind == "legacy-offsets" then
        entry = offsetPoolEntry(array, index)
    else
        local entries, slot

        if Layout.namePoolKind == "legacy-flat" then
            entries, slot = readEncrypted("GNamesBlock", array), index
        else
            local chunks = Layout.namePoolKind == "legacy-chunk-table" and readEncrypted("GNamesBlock", array) or array

            entries = chunks ~= 0 and readEncrypted("GNamesBlock", chunks + Layout.pointerSize * math.floor(index / LEGACY_ELEMENTS_PER_CHUNK)) or 0
            slot = index % LEGACY_ELEMENTS_PER_CHUNK
        end

        entry = entries ~= 0 and readEncrypted("GNamesEntry", entries + Layout.pointerSize * slot) or 0
    end

    entry = decrypt("GNamesEntryAddress", entry, index)

    if entry == 0 then
        return ""
    end

    local buffer = Memory.readBytes(entry + Layout.legacyNameOffset, LEGACY_NAME_LENGTH)
    local length

    buffer, length = decryptName(buffer, LEGACY_NAME_LENGTH, false, index)

    return narrowText(buffer, length)
end

-- The text of a name table entry.
function MDK.resolveName(index)
    local name = names[index]

    if not name and Decryption.GNamesResolve then
        name = Decryption.GNamesResolve(index + 0ULL)

        if name == "" then
            name = nil
        end
    end

    if not name then
        name = Layout.namePoolKind == "pool" and readPoolEntry(index) or Layout.namePoolKind ~= "pool" and readLegacyEntry(index) or ""
        names[index] = name
    end

    return name
end

-- The text of a name; the function decrypts its first 8 bytes.
local function nameText(buffer, offset, decryptName, address)
    local usesDisplayIndex = Layout.namePoolKind ~= "pool" and Layout.casePreservingName and Layout.nameDisplayIndexOffset >= 0
    local data = ffi.new("uint8_t[?]", NAME_BUFFER_SIZE)

    ffi.copy(data, buffer + offset, Layout.nameSize)

    if Decryption[decryptName] then
        decryptBytes(decryptName, data, 8, address)
    end

    local text = MDK.resolveName(numberAt("uint32_t", data, usesDisplayIndex and Layout.nameDisplayIndexOffset or Layout.nameComparisonIndexOffset))
    local number = Layout.nameNumberOffset >= 0 and numberAt("int32_t", data, Layout.nameNumberOffset) or 0

    return number > 0 and text .. "_" .. (number - 1) or text
end

local function nameAt(buffer, offset)
    return nameText(buffer, offset, Decryption.decryptsNamesLate and "FNameRecord" or "none", 0)
end

-- Values

local scalarKinds = {
    int8 = "int8_t", int16 = "int16_t", int32 = "int32_t", int64 = "int64_t",
    uint8 = "uint8_t", uint16 = "uint16_t", uint32 = "uint32_t", uint64 = "uint64_t",
    float = "float", double = "double",
}

local readers = {}
local readerOf
local newObject, newStruct

local function arrayHeader(buffer, offset)
    local address = pointerAt(buffer, offset)
    local count = numberAt("int32_t", buffer, offset + Layout.pointerSize)
    local capacity = numberAt("int32_t", buffer, offset + Layout.pointerSize + 4)

    if address == 0 or count <= 0 or count > capacity or capacity > MAXIMUM_ELEMENTS then
        return 0, 0
    end

    return address, count
end

local function splitArguments(text)
    local arguments, depth, start = {}, 0, 1

    for position = 1, #text do
        local character = text:sub(position, position)

        if character == "<" then
            depth = depth + 1
        elseif character == ">" then
            depth = depth - 1
        elseif character == "," and depth == 0 then
            arguments[#arguments + 1] = text:sub(start, position - 1)
            start = position + 2
        end
    end

    arguments[#arguments + 1] = text:sub(start)

    return arguments
end

local function setElements(buffer, offset, stride)
    local address, count = arrayHeader(buffer, offset)
    local elements = {}

    if count == 0 then
        return elements
    end

    local freeCount, flags = 0, nil

    if not Layout.compactContainers then
        freeCount = numberAt("int32_t", buffer, offset + 52)

        if freeCount < 0 or freeCount > count then
            return elements
        end

        local secondary = numberAt("uint64_t", buffer, offset + 32)
        flags = secondary ~= 0 and Memory.readBytes(secondary, math.ceil(count / 32) * 4) or buffer + offset + 16

        if secondary == 0 and count > INLINE_FLAG_WORDS * 32 then
            return elements
        end
    end

    local data = Memory.readBytes(address, count * stride)

    for index = 0, count - 1 do
        local isUsed = freeCount == 0 or bit.band(flags[math.floor(index / 8)], bit.lshift(1, index % 8)) ~= 0

        if isUsed then
            elements[#elements + 1] = index * stride
        end
    end

    return elements, data, address
end

local function structReader(struct)
    return {
        size = struct.size,
        stride = struct.stride,
        decrypt = hasHooks(struct.name, 0, struct.size) and function(buffer, offset, address)
            decryptMembers(struct.name, buffer + offset, 0, struct.size, address)
        end or nil,
        read = function(buffer, offset)
            local copy = ffi.new("uint8_t[?]", struct.size)
            ffi.copy(copy, buffer + offset, struct.size)

            return newStruct(copy, struct.name)
        end,
        write = function(buffer, offset, value)
            ffi.copy(buffer + offset, rawget(value, "__buffer"), struct.size)
        end,
    }
end

local function scalarReader(kind)
    local size, pointer = ffi.sizeof(kind), kind .. "*"
    local isLarge = kind == "int64_t" or kind == "uint64_t"

    return {
        size = size,
        read = function(buffer, offset)
            local value = ffi.cast(pointer, buffer + offset)[0]

            return isLarge and value or tonumber(value)
        end,
        write = function(buffer, offset, value)
            ffi.cast(pointer, buffer + offset)[0] = value
        end,
    }
end

local function objectReader(name, size)
    return {
        size = size,
        read = function(buffer, offset)
            return newObject(pointerAt(buffer, offset), name)
        end,
        write = function(buffer, offset, value)
            ffi.cast(pointerKind .. "*", buffer + offset)[0] = value and rawget(value, "__address") or 0
        end,
    }
end

local function arrayReader(elementType)
    local element = readerOf(elementType)
    local stride = element.stride or element.size

    return {
        size = Layout.pointerSize + 8,
        read = function(buffer, offset)
            local address, count = arrayHeader(buffer, offset)
            local data, elements = Memory.readBytes(address, count * stride + element.size), {}

            for index = 1, count do
                local position = (index - 1) * stride

                if element.decrypt then
                    element.decrypt(data, position, address + position)
                end

                elements[index] = element.read(data, position) or false
            end

            return elements
        end,
    }
end

local function setReader(elementType, stride)
    local element = readerOf(elementType)

    return {
        size = Layout.containerSize,
        read = function(buffer, offset)
            local positions, data, address = setElements(buffer, offset, stride)
            local elements = {}

            for index, position in ipairs(positions) do
                if element.decrypt then
                    element.decrypt(data, position, address + position)
                end

                elements[index] = element.read(data, position) or false
            end

            return elements
        end,
    }
end

local function mapReader(keyType, valueType, valueOffset, stride)
    local key, value = readerOf(keyType), readerOf(valueType)

    return {
        size = Layout.containerSize,
        read = function(buffer, offset)
            local positions, data, address = setElements(buffer, offset, stride)
            local elements = {}

            for index, position in ipairs(positions) do
                if key.decrypt then
                    key.decrypt(data, position, address + position)
                end

                if value.decrypt then
                    value.decrypt(data, position + valueOffset, address + position + valueOffset)
                end

                elements[index] = { Key = key.read(data, position), Value = value.read(data, position + valueOffset) }
            end

            return elements
        end,
    }
end

local function createReader(kind)
    if scalarKinds[kind] then
        return scalarReader(scalarKinds[kind])
    end

    if Types.enums[kind] then
        return scalarReader(scalarKinds[Types.enums[kind].storage])
    end

    if Types.structs[kind] then
        return structReader(Types.structs[kind])
    end

    if kind == "bool" then
        return {
            size = 1,
            read = function(buffer, offset) return buffer[offset] ~= 0 end,
            write = function(buffer, offset, value) buffer[offset] = value and 1 or 0 end,
        }
    end

    if kind == "void*" then
        return {
            size = Layout.pointerSize,
            read = pointerAt,
            write = function(buffer, offset, value) ffi.cast(pointerKind .. "*", buffer + offset)[0] = value end,
        }
    end

    if kind == "FName" then
        return {
            size = Layout.nameSize,
            read = nameAt,
            decrypt = Decryption.FNameRecord and not Decryption.decryptsNamesLate and function(buffer, offset, address)
                decryptBytes("FNameRecord", buffer + offset, 8, address)
            end or nil,
        }
    end

    if kind == "FString" then
        return {
            size = Layout.pointerSize + 8,
            read = function(buffer, offset)
                local address, count = arrayHeader(buffer, offset)

                return wideText(Memory.readBytes(address, count * 2), count)
            end,
        }
    end

    local size = kind:match("^byte%[(%d+)%]$")

    if size then
        size = tonumber(size)

        return { size = size, read = function(buffer, offset) return ffi.string(buffer + offset, size) end }
    end

    local target = kind:match("^(.*)%*$")

    if target then
        return objectReader(target, Layout.pointerSize)
    end

    local container, inner = kind:match("^(%w+)<(.*)>$")
    local arguments = splitArguments(inner)

    if container == "TArray" then
        return arrayReader(arguments[1])
    elseif container == "TSet" then
        return setReader(arguments[1], tonumber(arguments[2]))
    elseif container == "TMap" then
        return mapReader(arguments[1], arguments[2], tonumber(arguments[3]), tonumber(arguments[4]))
    elseif container == "TScriptInterface" then
        return objectReader(arguments[1], Layout.pointerSize * 2)
    end

    return {
        size = 8,
        read = function(buffer, offset) return MDK.objectAt(numberAt("int32_t", buffer, offset), arguments[1]) end,
    }
end

readerOf = function(kind)
    readers[kind] = readers[kind] or createReader(kind)

    return readers[kind]
end

local function readField(field, buffer, offset)
    local reader = readerOf(field[2])

    if field.bit then
        return bit.band(buffer[offset], bit.lshift(1, field.bit)) ~= 0
    end

    if not field.count then
        return reader.read(buffer, offset)
    end

    local values = {}

    for index = 1, field.count do
        values[index] = reader.read(buffer, offset + (index - 1) * reader.size) or false
    end

    return values
end

local function writeField(field, buffer, offset, value)
    if field.bit then
        local mask = bit.lshift(1, field.bit)
        buffer[offset] = value and bit.bor(buffer[offset], mask) or bit.band(buffer[offset], bit.bnot(mask))

        return
    end

    local reader = readerOf(field[2])

    if field.count or not reader.write then
        error("a member of type " .. field[2] .. " can't be written", 3)
    end

    reader.write(buffer, offset, value)
end

-- Objects

local Object = {}

-- Reads what the decryption script located for a type: GetRelativeLocation, GetPlayerName, ...
local function readLocated(object, name)
    local struct = Types.structs[rawget(object, "__type")]

    while struct and not (struct.located and struct.located[name]) do
        struct = struct.base and Types.structs[struct.base]
    end

    if not struct then
        return nil
    end

    local member, address = struct.located[name], rawget(object, "__address")

    if member.kind == "address" then
        return function() return decrypt(member.decrypt, address, 0) end
    end

    if member.kind == "text" then
        return function()
            local characters, count = arrayHeader(Memory.readBytes(address + member.offset, Layout.pointerSize + 8), 0)
            local buffer = Memory.readBytes(characters, count * 2)
            local units, length = ffi.cast("uint16_t*", buffer), 0

            while length < count and units[length] ~= 0 do
                units[length] = decrypt(member.decrypt, units[length], length) % 0x10000
                length = length + 1
            end

            return wideText(buffer, length)
        end
    end

    return function()
        local reader, located = readerOf(member.type), readLocated(object, member.address)()
        local buffer = Memory.readBytes(located, reader.size)

        if member.decrypt then
            for offset = 0, reader.size - 1, member.numberSize do
                decryptBytes(member.decrypt, buffer + offset, member.numberSize, located + offset)
            end
        end

        return reader.read(buffer, 0)
    end
end

local objectMeta = {
    __index = function(object, member)
        local field = Types.field(rawget(object, "__type"), member)

        if not field then
            return Object[member] or member == "Address" and rawget(object, "__address") or readLocated(object, member)
        end

        local size = field.bit and 1 or readerOf(field[2]).size * (field.count or 1)

        local address = rawget(object, "__address")
        local buffer = Memory.readBytes(address + field[1], size)

        decryptMembers(rawget(object, "__type"), buffer, field[1], size, address)

        return readField(field, buffer, 0)
    end,

    __newindex = function(object, member, value)
        local field = Types.field(rawget(object, "__type"), member)

        if not field then
            error(rawget(object, "__type") .. " has no member " .. tostring(member), 2)
        end

        local address, size = rawget(object, "__address") + field[1], field.bit and 1 or readerOf(field[2]).size

        if hasHooks(rawget(object, "__type"), field[1], size) then
            error(tostring(member) .. " is encrypted and can't be written", 2)
        end

        local buffer = Memory.readBytes(address, size)

        writeField(field, buffer, 0, value)
        Memory.writeBytes(address, buffer, size)
    end,

    __eq = function(left, right) return rawget(left, "__address") == rawget(right, "__address") end,
    __tostring = function(object) return string.format("0x%X", rawget(object, "__address")) end,
}

newObject = function(address, name)
    if address == 0 then
        return nil
    end

    return setmetatable({ __address = address, __type = name }, objectMeta)
end

local structMeta = {
    __index = function(struct, member)
        local field = Types.field(rawget(struct, "__type"), member)

        return field and readField(field, rawget(struct, "__buffer"), field[1])
    end,

    __newindex = function(struct, member, value)
        local field = Types.field(rawget(struct, "__type"), member)

        if not field then
            error(rawget(struct, "__type") .. " has no member " .. tostring(member), 2)
        end

        writeField(field, rawget(struct, "__buffer"), field[1], value)
    end,

    __tostring = function(struct) return rawget(struct, "__type") end,
}

newStruct = function(buffer, name)
    return setmetatable({ __buffer = buffer, __type = name }, structMeta)
end

-- An object at an address, as one of the generated classes (AActor, UWorld, ...).
function MDK.object(address, name)
    return newObject(address, name or "UObject")
end

local function pointerIn(object, offset, decryptName)
    return newObject(readEncrypted(decryptName, rawget(object, "__address") + offset), "UObject")
end

-- The same object as another class, without a check.
function Object:As(name)
    return newObject(rawget(self, "__address"), name)
end

function Object:GetAddress()
    return rawget(self, "__address")
end

function Object:GetClass()
    return pointerIn(self, Layout.objectClassOffset, "UObjectClassPrivate")
end

function Object:GetOuter()
    return pointerIn(self, Layout.objectOuterOffset, "UObjectOuterPrivate")
end

function Object:GetSuper()
    return pointerIn(self, Layout.structSuperOffset, "UStructSuperStruct")
end

function Object:GetName()
    local address = rawget(self, "__address") + Layout.objectNameOffset

    return nameText(Memory.readBytes(address, Layout.nameSize), 0, "UObjectNamePrivate", address)
end

-- The path of an object, such as /Script/Engine.Actor.
function Object:GetPathName()
    local parts, outer = { Object.GetName(self) }, Object.GetOuter(self)

    while outer and #parts <= MAXIMUM_DEPTH do
        table.insert(parts, 1, Object.GetName(outer))
        outer = Object.GetOuter(outer)
    end

    return table.concat(parts, ".")
end

-- The class and path of an object, such as World /Game/Maps/Entry.Entry.
function Object:GetFullName()
    local class = Object.GetClass(self)

    return (class and Object.GetName(class) or "None") .. " " .. Object.GetPathName(self)
end

-- Whether an object is of a class, given by its engine name (Actor for AActor), or of a class derived from it.
function Object:IsA(name)
    local class, depth = Object.GetClass(self), 0

    while class and depth < MAXIMUM_DEPTH do
        if Object.GetName(class):lower() == name:lower() then
            return true
        end

        class, depth = Object.GetSuper(class), depth + 1
    end

    return false
end

-- The object array

local function decodeItem(buffer, offset, address)
    if not Layout.objectsPackedItems then
        return decrypt("GObjectsItem", ffi.cast(pointerKind .. "*", buffer + offset + Layout.objectPointerOffset)[0], address)
    end

    local high = bit.band(numberAt("uint32_t", buffer, offset + 4), 0x1FFF)

    return decrypt("GObjectsItem", high * 2 ^ 35 + numberAt("uint32_t", buffer, offset + 8) * 8, address)
end

local function chunkAddress(index)
    return readEncrypted("GObjectsChunk", objectList + index * Layout.pointerSize)
end

function MDK.objectCount()
    local address = objectArray + Layout.numElementsOffset
    local count = decrypt("GObjectsNumElements", readNumber("uint32_t", address), address) % 2 ^ 32

    return count < 2 ^ 31 and count or 0
end

local function defaultItem(index)
    if not Layout.objectsChunked then
        return objectList + index * Layout.itemStride
    end

    local chunk = chunkAddress(math.floor(index / Layout.elementsPerChunk))

    return chunk ~= 0 and chunk + Layout.chunkPadding + index % Layout.elementsPerChunk * Layout.itemStride or 0
end

local function itemObject(index, name)
    local item = decrypt("GObjectsItemAddress", defaultItem(index), index)

    if item == 0 then
        return nil
    end

    return newObject(decodeItem(Memory.readBytes(item, Layout.itemStride), 0, item), name)
end

-- The object at an index of GObjects (from 0), nil for free slots.
function MDK.objectAt(index, name)
    if index < 0 or index >= MDK.objectCount() then
        return nil
    end

    return itemObject(index, name or "UObject")
end

-- Every object that exists: for object in MDK.objects() do ... end
function MDK.objects()
    local count, stride = MDK.objectCount(), Layout.itemStride
    local perChunk = Layout.objectsChunked and Layout.elementsPerChunk or math.max(count, 1)
    local index, buffer, firstItem = 0, nil, 0

    return function()
        while index < count do
            local slot = index % perChunk

            if slot == 0 and not Decryption.GObjectsItemAddress then
                local start = Layout.objectsChunked and chunkAddress(index / perChunk) or objectList
                local padding = Layout.objectsChunked and start ~= 0 and Layout.chunkPadding or 0

                firstItem = start + padding
                buffer = Memory.readBytes(firstItem, math.min(perChunk, count - index) * stride)
            end

            index = index + 1

            local object

            if buffer then
                object = newObject(decodeItem(buffer, slot * stride, firstItem + slot * stride), "UObject")
            else
                object = itemObject(index - 1, "UObject")
            end

            if object then
                return object
            end
        end

        return nil
    end
end

function MDK.findObject(path)
    local name = path:match("([^.]*)$"):lower()

    for object in MDK.objects() do
        if object:GetName():lower() == name and object:GetPathName():lower() == path:lower() then
            return object
        end
    end

    return nil
end

-- Every object of a generated class (AActor), derived classes and class defaults included.
function MDK.findObjects(typeName)
    local struct = assert(Types.structs[typeName], "there is no type " .. tostring(typeName))
    local name, found = struct.path:match("([^.]*)$"), {}

    for object in MDK.objects() do
        if object:IsA(name) then
            found[#found + 1] = object:As(typeName)
        end
    end

    return found
end

local function isDefaultObject(object)
    return object:GetName():lower():sub(1, 9) == "default__"
end

local function global(module, rva, name, decryptName)
    local base = rva ~= 0 and Memory.moduleBase(module)

    return base and newObject(readEncrypted(decryptName, base + rva), name) or nil
end

function MDK.findEngine()
    local engine = global(Layout.gEngineModule, Layout.gEngineRva, "UEngine", "GEngine")

    if engine then
        return engine
    end

    for object in MDK.objects() do
        if object:IsA("Engine") and not isDefaultObject(object) then
            return object:As("UEngine")
        end
    end

    return nil
end

local function worldFromManagers()
    local base = Layout.worldSignificanceManagersRva ~= 0 and Memory.moduleBase(Layout.worldSignificanceManagersModule)

    if not base then
        return nil
    end

    local map = base + Layout.worldSignificanceManagersRva
    local elements = readPointer(map)
    local count = math.min(math.max(readNumber("int32_t", map + 8), 0), 4096)
    local secondary = readPointer(map + 0x20)
    local flags = secondary ~= 0 and secondary or map + 0x10

    if elements == 0 then
        return nil
    end

    for _, valueOffset in ipairs({ 8, 16 }) do
        for index = 0, count - 1 do
            if bit.band(readNumber("uint8_t", flags + math.floor(index / 8)), bit.lshift(1, index % 8)) ~= 0 then
                local manager = newObject(readPointer(elements + index * (valueOffset + 16) + valueOffset) % 2 ^ 48, "UObject")
                local world = manager and manager:GetOuter()

                if world and world:IsA("World") then
                    return world:As("UWorld")
                end
            end
        end
    end

    return nil
end

-- The world the game is in: from GWorld if it is known, otherwise searched for in the objects.
function MDK.findWorld()
    local known = global(Layout.gWorldModule, Layout.gWorldRva, "UWorld", "GWorld") or worldFromManagers()

    if known then
        return known
    end

    local fallback

    for object in MDK.objects() do
        local class = object:GetClass()

        if class and class:GetName():lower() == "world" and not isDefaultObject(object) then
            local world = object:As("UWorld")

            if Layout.worldLevelCollectionsOffset < 0 then
                return world
            end

            local collections = world:GetAddress() + Layout.worldLevelCollectionsOffset
            local count = readNumber("int32_t", collections + Layout.pointerSize)

            if readPointer(collections) ~= 0 and count > 0 and count <= 64 then
                return world
            end

            fallback = fallback or world
        end
    end

    return fallback
end

-- The names and numbers of a generated enum.
function MDK.enum(name)
    return Types.enums[name] and Types.values(Types.enums[name])
end

-- Attaches to a process by name or PID; without one, to the game this MDK was generated from.
-- Returns true, or false and the reason.
function MDK.attach(nameOrId)
    local isAttached, reason = Memory.attach(nameOrId or Layout.processName)

    if not isAttached then
        return false, reason
    end

    names = {}

    local objectsModule, namesModule = Memory.moduleBase(Layout.gObjectsModule), Memory.moduleBase(Layout.gNamesModule)

    if objectsModule and namesModule and Layout.gObjectsRva ~= 0 and Layout.gNamesRva ~= 0 then
        if Decryption.Initialize then
            Decryption.Initialize()
        end

        objectArray, namePool = objectsModule + Layout.gObjectsRva, namesModule + Layout.gNamesRva
        objectArray, namePool = decrypt("GObjectsAddress", objectArray, objectArray), decrypt("GNamesAddress", namePool, namePool)
        objectList = objectArray + Layout.objectsOffset

        if not Layout.objectsInlineChunks then
            local encrypted = ffi.cast(pointerKind .. "*", Memory.readBytes(objectList, Layout.pointerSize))[0]
            objectList = decrypt("GObjectsObjects", bit.bxor(ffi.cast("uint64_t", encrypted), ffi.cast("uint64_t", Layout.pointerXorKey)), objectList)
        end

        if objectList ~= 0 and MDK.objectCount() > 0 then
            return true
        end
    end

    Memory.detach()

    return false, "GObjects and GNames couldn't be read"
end

function MDK.detach()
    Memory.detach()
end

return MDK
