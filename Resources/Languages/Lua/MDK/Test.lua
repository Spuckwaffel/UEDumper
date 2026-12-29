-- luajit Test.lua [process name or PID]

local folder = (arg[0]:match("^(.*[/\\])") or "./")

local MDK = dofile(folder .. "MDK.lua")
local process = arg[1] or MDK.layout.processName

if process == "" then
    io.stderr:write("Usage: luajit Test.lua <process name or PID>\n")
    os.exit(1)
end

local isAttached, reason = MDK.attach(process)

if not isAttached then
    io.stderr:write("Couldn't attach to " .. process .. ": " .. reason .. "\n")
    os.exit(1)
end

local function fullName(object)
    return object and object:GetFullName() or "None"
end

print(string.format("Attached to %s (PID %d), base 0x%X", MDK.memory.processName, MDK.memory.processId, MDK.memory.moduleBase()))
print(string.format("GObjects              %d objects", MDK.objectCount()))

for index = 0, 4 do
    print(string.format("  [%d] %s", index, fullName(MDK.objectAt(index))))
end

local world = MDK.findWorld()
print("UWorld                " .. tostring(world))
print("  Name                " .. fullName(world))

local level = world and world.PersistentLevel
local actors = level and level.Actors

if level then
    print("  PersistentLevel     " .. tostring(level))
end

if actors then
    print("  Actors              " .. #actors)

    for index = 1, math.min(#actors, 10) do
        local actor = actors[index]
        print(string.format("    [%d] %s %s", index - 1, actor and tostring(actor) or "0x0", actor and actor:GetName() or "None"))
    end
end

local instance = world and world.OwningGameInstance
local player = instance and instance.LocalPlayers and instance.LocalPlayers[1]
local controller = player and player.PlayerController

if controller then
    local pawn = controller.AcknowledgedPawn

    print("  PlayerController    " .. tostring(controller))
    print("  Pawn                " .. fullName(pawn))

    local root = pawn and pawn.RootComponent
    local location = root and root.RelativeLocation

    if location then
        print(string.format("  Location            %.1f %.1f %.1f", location.X, location.Y, location.Z))
    end
end
