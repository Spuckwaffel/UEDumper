# Lua
`ScriptEngine` (`Source/Script`) runs Lua 5.4 against the attached process. From the command line and MCP, globals persist between runs, and a run is stopped after 5 seconds. The base, coroutine, string, table, math and utf8 libraries are available; `io`, `os` and `debug` are not.

## Scripts in UEDumper
**Scripts** in the title bar opens an editor for Lua scripts once a game is attached. The scripts are the `.lua` files in the `Scripts` folder next to UEDumper; the examples come with it.

- **Run** (F5 or Ctrl+Enter) saves the script and runs it in the background. What it prints appears below as it is printed.
- **Stop** (Shift+F5) ends a script. There is no time limit here, so a script can loop for as long as you want: `while true do ... Sleep(100) end`. You can leave the screen while it runs.
- Every run starts fresh: globals of an earlier run are gone, and the agent's `run_lua` globals are separate.
- An error marks its line. Click the message to go there.
- **Export to C++** does the same as `export-lua`, into the open project.
- **Suggestions** appear while you type. After `object.` they list the fields of its class from the dump, with their type and the class they come from. They also cover object methods after `:`, enum values, class names in `IsA`, `Cast`, `As` and `FindObject`, the functions below, your own variables, and hook names in decryption scripts. Up and Down choose, Enter or Tab inserts, Esc closes, Ctrl+Space opens them.
- The editor follows types through `local` variables, `ipairs` loops, `Cast`, `As` and `---@param`, `---@type` and `---@return` comments. It shows no fields when it can't tell the type; adding such a comment helps.
- Tab and Shift+Tab indent, Ctrl+/ comments lines out, Ctrl+Z and Ctrl+Y undo and redo, Ctrl+S saves. Scripts are also saved when you run them, switch to another one or close UEDumper. Changes made in another editor are picked up.
- Scripts that use `GetWorld` or `FindObject` need a dump. Until there is one they are hidden; the last row of the list shows them anyway.
- Closing the project, changing the process and starting a dump have to wait until the script is stopped.

### Decryption scripts
The list also has the [decryption scripts](EngineConfig.md#decryption) in `Configs/Decryption`. The one in the game's engine config says "In use".

- **Test** saves the script and sets up the engine with it on the running game, with the same checks as a dump. It says which check fails, and changes neither the engine config nor the open dump.
- **Use for this game** writes the script into the engine config. The next dump uses it. When a dump is paused, go back with **Close scripts** and press **Continue**.
- A dump that is already open keeps the decryption it was made with.
- **Edit** next to **Decryption** in the engine config opens the script here.

## Functions
| Function | Does |
|---|---|
| `Process.IsAttached()`, `Process.Id()`, `Process.Name()` | The attached process |
| `Process.Base()`, `Process.MainModule()` | Main module base address, or a table with `Name`, `Path`, `Base` and `Size` |
| `Process.Modules()`, `Process.FindModule(name)` | All loaded modules, or one by file name |
| `Process.Regions()` | Every mapped memory region as a table with `Base`, `Size`, `Protection` (`rwx` style) and `Path` (empty for anonymous memory) |
| `Process.ReadU8/U16/U32/U64/I8/I16/I32/I64/Float/Double/Pointer(address)` | Read a value; unreadable memory reads as 0. `U64` and `Pointer` values with the top bit set come back as negative Lua integers with the same bits |
| `Process.WriteU8/.../Double(address, value)` | Write a value, returns whether it was written |
| `Process.ReadBytes(address, count)`, `Process.WriteBytes(address, bytes)` | Raw bytes as a Lua string, up to 256 MB per read |
| `Process.ReadString(address, maxLength)`, `Process.ReadWideString(address, maxLength)` | Null-terminated text, UTF-16 converted to UTF-8 |
| `Process.FindPattern(signature, start, size)` | Every address in the main module that matches a signature such as `"48 8B 05 ? ? ? ?"`, as a table. With `start` and `size`, only that range is searched |
| `Hex(value, width)` | Formats a number as `0x…` |
| `Bits.Rol8/16/32/64(value, count)`, `Bits.Ror8/16/32/64(value, count)` | Rotate within the width; the result is zero-extended |
| `Bits.Bswap16/32/64(value)` | Byte swap |
| `Bits.Clmul(a, b)`, `Bits.ClmulHigh(a, b)` | Low and high 64 bits of the carry-less product (`pclmulqdq`) |
| `Bits.Pshufb(bytes, control)` | `pshufb` on byte strings: each control byte picks `bytes[control & 0xF]`, or zero when its high bit is set |
| `Sleep(milliseconds)` | Waits. The game keeps running |
| `print(...)`, `Log(...)` | Output returned to the caller; `Log` also writes to UEDumper's log |

After a dump, game objects are typed by the dump. Members are read and written by their C++ name; values follow the member's type:

| Function | Does |
|---|---|
| `GetWorld()` | The `UWorld` behind GWorld, or nil |
| `FindObject(path, className)` | The object with that path name if it is a `className` (default `UObject`), or nil |
| `object.Member`, `object.Member = value` | Reads or writes a reflected member. Numbers, enums and booleans become Lua values, object pointers become objects or nil, `FString` and `FName` become strings, structs and `TArray` read through to game memory |
| `object:GetName()`, `object:GetPathName()` | The object's name and path |
| `object:IsA(className)`, `object:Cast(className)`, `object:As(className)` | Class check, checked cast (nil if it isn't one) and unchecked cast |
| `object:Address()`, `struct:Address()` | The address in game memory |
| `#array`, `array[i]`, `ipairs(array)` | Length and 1-based elements of a `TArray` |
| `EnumName.Value` | An enum value, by its C++ name with or without the `EnumName__` prefix |

## Exporting Lua to C++
A script that sticks to the game object API can be translated into C++ for the MDK (external, reads memory) and the internal SDK (a DLL inside the game), You can write and test a feature live in Lua, then compile it. `UEDumperCLI export-lua` and the `export_lua` MCP tool write `Scripts/<Name>.hpp` and `Scripts/ScriptRuntime.hpp` into the project's `MDK` and `InternalSDK` folders. The entry point is `Scripts::<Name>::Run(std::ostream& output)`, and `print` writes to `output`. Include the header after `MDKImports.h` (after `Memory::Attach`) or `SDK.h`.

```lua
---@param component USceneComponent
---@return string
local function Describe(component)
	local location = component.RelativeLocation
	return "(" .. location.X .. ", " .. location.Y .. ", " .. location.Z .. ")"
end

local world = GetWorld()
if not world then
	return
end

for index, player in ipairs(world.GameState.PlayerArray) do
	local pawn = player.PawnPrivate

	if pawn then
		print(index, player.PlayerNamePrivate, Describe(pawn.RootComponent))
	end
end
```

The exporter checks the script against the dump and reports every problem with its line instead of writing code that wouldn't compile. What it accepts:

- `local` variables only. A variable keeps the type of its first value; one that starts as nil needs `---@type <type>` above it. Types are `integer`, `number`, `boolean`, `string` and class or struct names from the dump.
- Functions at the top level of the script, with `---@param name <type>` for every parameter. The return type comes from the first `return` or `---@return <type>`; functions can't return structs.
- `if`/`elseif`/`else`, `while`, numeric `for` with a literal step, `for index, element in ipairs(array)`, `break`, `return`, `do ... end`.
- Arithmetic with Lua's integer and float rules (`//` and `%` round toward negative infinity, `/` and `^` give floats), comparisons, `not` on booleans and objects, `..` on strings and numbers, `#` on arrays and strings, `tostring`, `Hex`, `print`/`Log`, and `math.floor`, `ceil`, `abs`, `sqrt`, `sin`, `cos`, `tan`, `exp`, `atan`, `min`, `max`, `pi`, `huge`.
- `and` and `or` give one of their two sides, like in Lua: `object and object.Child`, `first or second` and `ready and 5 or 7` work, as long as both possible results have the same type. As conditions they take any mix of booleans and objects.
- A C++ variable has one type, so when `and` stops at a false or nil left side, the result is null for objects and false for booleans. `flag and 1 or 2.5` is always a number with decimals.
- Not supported: tables, closures, globals, `pairs`, string library calls, multiple assignment, `Process.*`, array element writes and game functions (UFunctions).
- `FName` members, `GetName`, `GetPathName`, `IsA`, `Cast`, `FindObject` and `As` work for both targets. The MDK versions go through `MDKRuntime`; `IsA`, `Cast` and `FindObject` compare engine class names there (`Actor` for `AActor`).
- `GetWorld()` reads GWorld from the engine config through the `GWorld` decryption hook. Without a GWorld RVA, the MDK version searches GObjects with `MDKRuntime::FindWorld`. The MDK version starts each `Run` with `MDKHandler::NewFrame()`.
