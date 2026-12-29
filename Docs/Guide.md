# Guide

From the first dump to your own program using it. Each step builds on the one before, but you can stop as soon as you have what you need. Ready-made files for most steps are in [Examples](../Examples/README.md).

1. [Prepare](#1-prepare)
2. [Make the first dump](#2-make-the-first-dump)
3. [Look around](#3-look-around)
4. [Fix the offsets](#4-fix-the-offsets)
5. [Handle encryption](#5-handle-encryption)
6. [Run Lua scripts](#6-run-lua-scripts)
7. [Use the dump in C++](#7-use-the-dump-in-c)
8. [After a game update](#8-after-a-game-update)
9. [Troubleshooting](#troubleshooting)

Use UEDumper on games you're allowed to inspect, and offline where you can. An anticheat can notice that another program reads the game.

## 1. Prepare

Download UEDumper or [build it](../README.md#building). It keeps `Configs` and `Projects` next to the executable, so put it in a folder it can write to.

Reading another process needs permission:

- **Windows:** run UEDumper as administrator if attaching is denied.
- **Linux:** give both programs the permission. Repeat this after every update or rebuild, because replacing the file removes it:

```sh
sudo setcap cap_sys_ptrace=eip ./UEDumper
sudo setcap cap_sys_ptrace=eip ./UEDumperCLI
```

Games running through Proton or Wine work the same way as native ones.

## 2. Make the first dump

Start the game and **load into a map**. GWorld can only be found while a world is loaded, and classes the game hasn't loaded yet are missing from the dump.

1. In UEDumper, start a new project and enter a **Project name**.
2. Under **Process**, type the executable's name and press **Find**, or pick it from the process list. Pick the game itself, usually `...-Win64-Shipping.exe`, not its launcher. **Change** lets you pick another one.
3. Press **Dump game**. If the game has no config yet, UEDumper finds the engine version and the offsets and saves them. With **Dumpspace** you can download a config someone else made instead (UEDumper asks before it goes online the first time), and **Set up** lets you enter everything yourself. The dump screen shows every setup step while it runs and how long it took, and **Cancel** stops the dump.

The same on the command line:

```sh
UEDumperCLI processes --filter shipping
UEDumperCLI dump --process MyGame-Win64-Shipping.exe --save-config --all
```

If that works and the names look normal, skip ahead to [step 6](#6-run-lua-scripts) or [step 7](#7-use-the-dump-in-c).

## 3. Look around

- **Ctrl K** searches every object. Try `PlayerState` or `Character`.
- Click a type to open it. **Alt &larr;** goes back.
- **Live editor** shows real values while the game runs. **Add inspector** opens an object, and **Find path** lists the chains of members that lead from its class to a member name, which you can use in your own code.
- **Project &rarr; Save project** keeps the dump, so you can open and generate from it later without the game.

A quick check that the dump is right: open the world in the live editor and follow `GameState` &rarr; `PlayerArray` to your own player. If the name is yours, the names, objects and offsets are all correct.

## 4. Fix the offsets

UEDumper finds GNames, GObjects, GWorld and the rest by itself. When one is missing, check these in order:

1. Load into a map and press **Find offsets** in the engine config, or run `UEDumperCLI find-offsets`. It says how each one was found, or why it wasn't.
2. Look the global up in a disassembler and enter its RVA, which is its address minus the module's base.
3. Better, use a signature of the code that reads the global, because it usually survives game updates. Take the bytes around an instruction such as `48 8B 1D ? ? ? ?` (`mov rbx, [rip+...]`) and replace the four displacement bytes with `?`.

```toml
[Offsets.GWorld]
Signature = "48 8B 1D ? ? ? ? 48 85 DB 74 ? 41 B0 01"
Resolve = "relative"
DisplacementOffset = 3
InstructionSize = 7
```

`DisplacementOffset` is where the `?` bytes start, and `InstructionSize` is the length of the whole instruction. If the address you get is a little before or after the one you need, move it with `Add = 0x10` or `Sub = 0x10`. Changing the signature in the dialog sets all of these back to their defaults. [FindSignature.lua](../Examples/Lua/FindSignature.lua) shows how many matches a signature has and where they lead. You want one match, or several leading to the same global. It needs a working dump, so use it to replace RVAs with signatures.

If only a few members are wrong, override them under **Member offsets**. See [ManualOffsets.toml](../Examples/Configs/ManualOffsets.toml).

## 5. Handle encryption

Skip this unless something looks encrypted:

| What you see | What is likely encrypted | Hooks |
|---|---|---|
| Names are unreadable but have sensible lengths | The characters | `FName.Character` |
| Names are cut off, far too long or empty | The name header, or the name index | `FName.Header`, `FName.ComparisonIndex` |
| GObjects is right, but no objects are found | The object array | `GObjects.Objects`, `GObjects.Chunk`, `GObjects.Item`, `GObjects.NumElements` |
| Objects are found, but their classes or outers aren't | The object's own members | `UObject.ClassPrivate`, `UObject.OuterPrivate` |
| The dump is fine, but one member is nonsense in the live editor | That member | `AActor.RootComponent` and so on |

When a dump pauses, its report names the failed check, the likely hooks and the raw values. An AI agent can also do this step for you: see [Repairing a dump](Repair.md).

A wrong offset or layout can look the same, so rule out [step 4](#4-fix-the-offsets) first.
Then:

1. In a disassembler, find a function that uses the value and read what it does between loading it and using it. That's usually a few XOR, rotate, add or byte swap instructions.
2. Write the same steps in Lua. Use `Bits.Rol64`, `Bits.Ror64`, `Bits.Bswap64` and so on, and `~` for XOR.

```lua
Decrypt["UObject.ClassPrivate"] = function(value, address)
	if value == 0 then
		return 0
	end

	return Bits.Ror64(value ~ 0x5A17C3D4E5F6, 17)
end
```

3. Write it under **Scripts** → **Decryption** in the title bar, press **Test** to try it on the running game, then **Use for this game**. Or save it as `Configs/Decryption/MyGame.lua` yourself and enter `Decryption/MyGame.lua` under **Decryption** in the engine config.
4. Dump again. Do one hook at a time, starting with the names, because readable names tell you whether the rest is right.

[Examples/Decryption](../Examples/README.md#decryption) has a script for each case above, and [Decryption](EngineConfig.md#decryption) lists every hook. Mask 32-bit results with `& 0xFFFFFFFF`, because Lua's integers are 64-bit.

## 6. Run Lua scripts

Scripts read and write the game through the dumped names, without a compiler:

```lua
local world = GetWorld()

for index, player in ipairs(world.GameState.PlayerArray) do
	print(index, player.PlayerNamePrivate)
end
```

Open **Scripts** in the title bar, pick an example or press **+** for a new script, and press **Run** (F5). The output appears below. A script can loop until you press **Stop**, with `Sleep(milliseconds)` in the loop; [WatchPlayers.lua](../Examples/Lua/WatchPlayers.lua) shows how.

Scripts also run from the command line:

```sh
UEDumperCLI run-lua --process MyGame-Win64-Shipping.exe --project Projects/MyGame/MyGame.uedproj --script Players.lua
```

`--project` uses the saved dump, which starts much faster. Leave it out to dump the game first. An AI tool connected to the [MCP server](Mcp.md) can run scripts too, for up to 5 seconds each.

Start with [Players.lua](../Examples/Lua/Players.lua), then [NearbyActors.lua](../Examples/Lua/NearbyActors.lua). [Lua](Lua.md) describes the whole API.

## 7. Use the dump in C++

There are two kinds of project. Pick by where your code runs:

| | MDK | Internal SDK |
|---|---|---|
| Runs | As its own program | Inside the game, as a DLL or shared object |
| Reads members | Yes | Yes |
| Calls game functions | No | Yes |
| Can crash the game | Only by writing bad values | Yes |

A script that works in Lua can be exported to C++ for both, so you can try an idea in Lua first. For the MDK:

```sh
UEDumperCLI generate --project Projects/MyGame/MyGame.uedproj --mdk --output MyGame
UEDumperCLI export-lua --project Projects/MyGame/MyGame.uedproj --script Examples/Lua/Players.lua --mdk --output MyGame
cp Examples/Cpp/MDK/Main.cpp MyGame/MDK/Test/Main.cpp
cd MyGame/MDK && ./build.sh
```

`build.sh` prints where it put `MDKTest`. Run it while the game is running, with the game's executable as its argument: `MDKTest MyGame-Win64-Shipping.exe`. The name can be left out when the MDK was made by `dump` with the game attached. On Linux it needs the same `setcap` as UEDumper.

For the internal SDK, use `--internal-sdk`, copy [InternalSDK/Main.cpp](../Examples/Cpp/InternalSDK/Main.cpp) to `MyGame/InternalSDK/Example/Main.cpp` and build in `MyGame/InternalSDK`. Load the DLL into the game with an injector of your choice. The example writes to `SDKExample.log` in the game's working folder. It calls game functions from its own thread, which is fine for trying out simple getters. For anything that changes the game, call from the game's own thread, for example from a ProcessEvent hook.

The SDK and the MDK also come in Rust, C# and Lua: see [Rust, C# and Lua](Languages.md).

On Windows, use `build.bat` instead of `./build.sh`. Generating again replaces the generated files, so keep your own code somewhere else.

## 8. After a game update

Offsets change with almost every update, and decryption keys often do.

1. In the engine config, clear the offsets that are RVAs, so they are searched for again. Signatures can stay.
2. Load into a map and dump again. [UpdateDump](../Examples/README.md#automation) writes everything into a dated folder, so you can compare it with the last one.
3. If names or objects are wrong now, check the decryption script first.
4. Generate the projects and export the Lua scripts again, then rebuild. The exporter tells you when a member a script uses is gone or renamed.

## Troubleshooting

| Problem | Try |
|---|---|
| **Access denied** | Windows: run as administrator. Linux: `setcap` from [step 1](#1-prepare), again after each update. With an anticheat, a [memory provider](MemoryProvider.md) may be needed |
| **The process isn't running** | Pick it from the process list. The game's process often has another name than its launcher |
| **The engine version wasn't found in the game** | Set the version by hand in the engine config. The game's `.exe` properties often show it |
| **GNames or GObjects couldn't be resolved** | [Step 4](#4-fix-the-offsets). If they are encrypted, use `Find` hooks as in [FindGlobals.lua](../Examples/Decryption/FindGlobals.lua) |
| **No World is loaded yet** | Load into a map, then try again |
| Names are unreadable | [Step 5](#5-handle-encryption). If only member and function names look like `24516F6F1`, they are hashed: see [Obfuscated names](EngineConfig.md#obfuscated-names) |
| A class is missing | The game hasn't loaded it. Dump again where it's used, for example in a match |
| A Lua script says a member doesn't exist | Search for the class with **Ctrl K**. Its name may differ in your engine version |
| `MDKTest` finds no players | Load into a map. If the game was updated, dump and generate again |

For more detail, run `UEDumperCLI` with `--verbose`, or use **Project &rarr; Export log**. Include that log when you report a problem.
