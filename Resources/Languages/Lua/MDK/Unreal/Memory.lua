-- Finds the game, attaches to it and reads and writes its memory. Needs LuaJIT.

local ffi = require("ffi")
local bit = require("bit")

local PAGE_SIZE = 0x1000

local Memory = { processId = nil, processName = "" }
local platform

local function baseName(path)
    return path:match("([^/\\]*)$")
end

local function withoutExtension(name)
    return (name:lower():gsub("%.exe$", ""))
end

local function nameMatches(candidate, wanted)
    return candidate ~= "" and withoutExtension(candidate) == withoutExtension(wanted)
end

local function linux()
    ffi.cdef [[
        typedef struct { void* base; size_t length; } mdk_iovec;
        typedef struct { uint64_t inode; int64_t offset; uint16_t length; uint8_t type; char name[256]; } mdk_dirent;

        ssize_t process_vm_readv(int process, const mdk_iovec* local, unsigned long localCount, const mdk_iovec* remote, unsigned long remoteCount, unsigned long flags);
        ssize_t process_vm_writev(int process, const mdk_iovec* local, unsigned long localCount, const mdk_iovec* remote, unsigned long remoteCount, unsigned long flags);
        void* opendir(const char* path);
        mdk_dirent* readdir(void* directory);
        int closedir(void* directory);
        ssize_t readlink(const char* path, char* buffer, size_t size);
        int getpid(void);
    ]]

    local COMM_LENGTH = 15
    local NOT_PERMITTED, ACCESS_DENIED = 1, 13
    local ELF_SIGNATURE, DOS_SIGNATURE = 0x464C457F, 0x5A4D

    local system = {}
    local process
    local localVector, remoteVector = ffi.new("mdk_iovec[1]"), ffi.new("mdk_iovec[1]")

    local function readText(id, entry)
        local file = io.open("/proc/" .. id .. "/" .. entry, "rb")

        if not file then
            return ""
        end

        local text = file:read("*a") or ""
        file:close()

        return text
    end

    local function argumentZero(id)
        return readText(id, "cmdline"):match("^[^%z]*")
    end

    local function comm(id)
        return (readText(id, "comm"):gsub("\n$", ""))
    end

    local function executablePath(id)
        local buffer = ffi.new("char[4096]")
        local length = tonumber(ffi.C.readlink("/proc/" .. id .. "/exe", buffer, 4096))

        return length > 0 and ffi.string(buffer, length) or ""
    end

    local function processMatches(id, wanted)
        if nameMatches(baseName(argumentZero(id)), wanted) or nameMatches(baseName(executablePath(id)), wanted) then
            return true
        end

        local short = comm(id):lower()

        return #short >= COMM_LENGTH and wanted:lower():sub(1, #short) == short
    end

    local function processName(id)
        local short = comm(id):lower()

        for _, path in ipairs({ executablePath(id), argumentZero(id) }) do
            local name = baseName(path)

            if name ~= "" and name:lower():sub(1, #short) == short then
                return name
            end
        end

        local argument = baseName(argumentZero(id))

        return argument:lower():match("%.exe$") and argument or comm(id)
    end

    function system.find(name)
        local directory = ffi.C.opendir("/proc")
        local found, largest = nil, -1

        while true do
            local entry = ffi.C.readdir(directory)

            if entry == nil then
                break
            end

            local id = tonumber(ffi.string(entry.name))

            if id and id ~= ffi.C.getpid() and processMatches(id, name) then
                local pages = tonumber(readText(id, "statm"):match("^%d+ (%d+)")) or 0

                if pages > largest then
                    found, largest = id, pages
                end
            end
        end

        ffi.C.closedir(directory)
        return found
    end

    local function transfer(call, address, buffer, size)
        localVector[0].base, localVector[0].length = ffi.cast("void*", buffer), size
        remoteVector[0].base, remoteVector[0].length = ffi.cast("void*", ffi.cast("uintptr_t", address)), size

        return call(process, localVector, 1, remoteVector, 1, 0) == size
    end

    function system.read(address, buffer, size)
        return transfer(ffi.C.process_vm_readv, address, buffer, size)
    end

    function system.write(address, buffer, size)
        if transfer(ffi.C.process_vm_writev, address, buffer, size) then
            return true
        end

        local file = io.open("/proc/" .. process .. "/mem", "r+b")

        if not file then
            return false
        end

        file:setvbuf("no")
        local isWritten = file:seek("set", address) and file:write(ffi.string(buffer, size))
        file:close()

        return isWritten and true or false
    end

    local function number(kind, address)
        local value = ffi.new(kind .. "[1]")

        return system.read(address, value, ffi.sizeof(value)) and tonumber(value[0]) or 0
    end

    local function mappings(id)
        local list = {}

        for line in readText(id, "maps"):gmatch("[^\n]+") do
            local first, offset, path = line:match("^(%x+)%-%x+ %S+ (%x+) %S+ %S+%s+(.+)$")

            if path and path:sub(1, 1) ~= "[" then
                list[#list + 1] = { start = tonumber(first, 16), offset = tonumber(offset, 16), path = path }
            end
        end

        return list
    end

    local function elfImageSize(address)
        if number("uint32_t", address) ~= ELF_SIGNATURE or number("uint8_t", address + 4) ~= 2 then
            return 0
        end

        local segments, count, size = address + number("uint64_t", address + 32), number("uint16_t", address + 56), 0

        for index = 0, count - 1 do
            local segment = segments + index * 56

            if number("uint32_t", segment) == 1 then
                size = math.max(size, number("uint64_t", segment + 16) + number("uint64_t", segment + 40))
            end
        end

        return size
    end

    local function isWineExecutable(mapping)
        if mapping.path:sub(1, 7) ~= "/memfd:" or number("uint16_t", mapping.start) ~= DOS_SIGNATURE then
            return false
        end

        local header = mapping.start + number("uint32_t", mapping.start + 0x3C)

        return number("uint32_t", header) == 0x4550
            and number("uint16_t", header + 24) == 0x20B
            and bit.band(number("uint16_t", header + 22), 0x2000) == 0
            and number("uint64_t", header + 48) == mapping.start
    end

    local function lowestImage(list, matches)
        local image, view

        for _, mapping in ipairs(list) do
            local hasHeader = mapping.offset == 0 and matches(mapping) and (number("uint16_t", mapping.start) == DOS_SIGNATURE or number("uint32_t", mapping.start) == ELF_SIGNATURE)

            if hasHeader then
                local size, isView = elfImageSize(mapping.start), true

                for _, other in ipairs(list) do
                    if size == 0 or (other.path == mapping.path and other.start > mapping.start and other.start < mapping.start + size) then
                        isView = false
                        break
                    end
                end

                if isView then
                    view = view or mapping.start
                else
                    image = image or mapping.start
                end
            end
        end

        return image or view
    end

    function system.open(id)
        process = id
        local list = mappings(id)

        if #list == 0 then
            local isRunning = comm(id) ~= ""

            return nil, isRunning and "access was denied (run as root, or allow ptrace)" or "the process was not found"
        end

        local probe = ffi.new("uint8_t[1]")

        if not system.read(list[1].start, probe, 1) and (ffi.errno() == NOT_PERMITTED or ffi.errno() == ACCESS_DENIED) then
            return nil, "access was denied (run as root, or allow ptrace)"
        end

        local name, executable = processName(id), executablePath(id)

        local base = lowestImage(list, isWineExecutable)
            or lowestImage(list, function(mapping) return nameMatches(baseName(mapping.path), name) end)
            or lowestImage(list, function(mapping) return mapping.path == executable end)

        if not base then
            return nil, "the main module of the process was not found"
        end

        return name, base
    end

    function system.module(name)
        local list, views = {}, 0

        for _, mapping in ipairs(mappings(process)) do
            if baseName(mapping.path):lower() == name:lower() then
                list[#list + 1] = mapping
                views = views + (mapping.offset == 0 and 1 or 0)
            end
        end

        for index = 1, views >= 2 and #list - 1 or 0 do
            if list[index].offset == 0 and list[index + 1].start < list[index].start + elfImageSize(list[index].start) then
                return list[index].start
            end
        end

        return list[1] and list[1].start
    end

    function system.close() end

    return system
end

local function windows()
    ffi.cdef [[
        typedef struct { uint32_t size, usage, id; uintptr_t heap; uint32_t module, threads, parent; int32_t priority; uint32_t flags; char name[260]; } mdk_process_entry;
        typedef struct { uint32_t size, moduleId, processId, globalUsage, processUsage; uint8_t* base; uint32_t length; void* handle; char name[256]; char path[260]; } mdk_module_entry;
        typedef struct { uint32_t size, faults; size_t peakWorkingSet, workingSet, quotas[6]; } mdk_memory_counters;

        void* OpenProcess(uint32_t access, int inherit, uint32_t id);
        int CloseHandle(void* handle);
        int ReadProcessMemory(void* process, const void* address, void* buffer, size_t size, size_t* done);
        int WriteProcessMemory(void* process, void* address, const void* buffer, size_t size, size_t* done);
        void* CreateToolhelp32Snapshot(uint32_t flags, uint32_t id);
        int Process32First(void* snapshot, mdk_process_entry* entry);
        int Process32Next(void* snapshot, mdk_process_entry* entry);
        int Module32First(void* snapshot, mdk_module_entry* entry);
        int Module32Next(void* snapshot, mdk_module_entry* entry);
        int K32GetProcessMemoryInfo(void* process, mdk_memory_counters* counters, uint32_t size);
        uint32_t GetCurrentProcessId(void);
        uint32_t GetLastError(void);
    ]]

    local kernel = ffi.load("kernel32")
    local PROCESS_ACCESS = 0x0008 + 0x0010 + 0x0020 + 0x1000
    local INVALID_HANDLE = ffi.cast("void*", -1)

    local system = {}
    local handle, process
    local done = ffi.new("size_t[1]")

    local function pointer(address)
        return ffi.cast("void*", ffi.cast("uintptr_t", address))
    end

    local function entries(flags, id, kind, first, following, visit)
        local snapshot = kernel.CreateToolhelp32Snapshot(flags, id)

        if snapshot == INVALID_HANDLE then
            return
        end

        local entry = ffi.new(kind)
        entry.size = ffi.sizeof(entry)

        local isFound = first(snapshot, entry)

        while isFound ~= 0 and not visit(entry) do
            isFound = following(snapshot, entry)
        end

        kernel.CloseHandle(snapshot)
    end

    local function workingSet(id)
        local opened = kernel.OpenProcess(0x1000, 0, id)

        if opened == nil then
            return 0
        end

        local counters = ffi.new("mdk_memory_counters")
        local isRead = kernel.K32GetProcessMemoryInfo(opened, counters, ffi.sizeof(counters))
        kernel.CloseHandle(opened)

        return isRead ~= 0 and tonumber(counters.workingSet) or 0
    end

    function system.find(name)
        local found, largest = nil, -1

        entries(0x2, 0, "mdk_process_entry", kernel.Process32First, kernel.Process32Next, function(entry)
            if entry.id ~= 0 and entry.id ~= kernel.GetCurrentProcessId() and nameMatches(ffi.string(entry.name), name) then
                local size = workingSet(entry.id)

                if size > largest then
                    found, largest = tonumber(entry.id), size
                end
            end
        end)

        return found
    end

    function system.module(name)
        local base, foundName

        entries(0x8 + 0x10, process, "mdk_module_entry", kernel.Module32First, kernel.Module32Next, function(entry)
            foundName = ffi.string(entry.name)

            if not name or foundName:lower() == name:lower() then
                base = tonumber(ffi.cast("uintptr_t", entry.base))
                return true
            end
        end)

        return base, foundName
    end

    function system.open(id)
        process = id
        handle = kernel.OpenProcess(PROCESS_ACCESS, 0, id)

        if handle == nil then
            handle = nil

            return nil, kernel.GetLastError() == 5 and "access was denied (run as administrator)" or "the process was not found"
        end

        local base, name = system.module(nil)

        if not base then
            system.close()

            return nil, "the main module of the process was not found"
        end

        return name, base
    end

    function system.close()
        if handle then
            kernel.CloseHandle(handle)
            handle = nil
        end
    end

    function system.read(address, buffer, size)
        return kernel.ReadProcessMemory(handle, pointer(address), buffer, size, done) ~= 0 and done[0] == size
    end

    function system.write(address, buffer, size)
        return kernel.WriteProcessMemory(handle, pointer(address), buffer, size, done) ~= 0 and done[0] == size
    end

    return system
end

platform = ffi.os == "Windows" and windows() or linux()

local modules = {}
local mainModule

-- Attaches to a process by name or PID. With several of the same name, the largest one is used.
-- Returns true, or false and the reason.
function Memory.attach(nameOrId)
    Memory.detach()

    local id = tonumber(nameOrId) or platform.find(nameOrId)

    if not id then
        return false, "the process was not found"
    end

    local name, base = platform.open(id)

    if not name then
        return false, base
    end

    Memory.processId, Memory.processName, mainModule = id, name, base

    return true
end

function Memory.detach()
    platform.close()
    Memory.processId, Memory.processName, mainModule, modules = nil, "", nil, {}
end

-- Address of a loaded module. Without a name it is the main module.
function Memory.moduleBase(name)
    if not mainModule or not name or name == "" then
        return mainModule
    end

    modules[name] = modules[name] or platform.module(name)

    return modules[name]
end

-- Returns a byte buffer, and whether all of it could be read. Pages that can't be read are zeros.
function Memory.readBytes(address, size)
    local buffer = ffi.new("uint8_t[?]", size)

    if not mainModule or address == 0 or size == 0 then
        return buffer, false
    end

    if platform.read(address, buffer, size) then
        return buffer, true
    end

    local isComplete, position = true, 0

    while position < size do
        local current = address + position
        local length = math.min(size - position, PAGE_SIZE - current % PAGE_SIZE)

        if not platform.read(current, buffer + position, length) then
            ffi.fill(buffer + position, length)
            isComplete = false
        end

        position = position + length
    end

    return buffer, isComplete
end

function Memory.writeBytes(address, buffer, size)
    return mainModule ~= nil and address ~= 0 and platform.write(address, buffer, size)
end

return Memory
