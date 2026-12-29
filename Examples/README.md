# Examples

New to UEDumper? Start with the [guide](../Docs/Guide.md). It uses these files along the way.

The offsets, signatures and keys in the configs and decryption scripts are made up. They show the format, so replace them with your game's values.

## Configs

Copy one to `Configs/<executable>.toml` next to UEDumper (`Configs/MyGame-Win64-Shipping.toml` for `MyGame-Win64-Shipping.exe`) and change it. [Engine config](../Docs/EngineConfig.md) lists every setting.

| File | Shows |
|---|---|
| [Auto.toml](Configs/Auto.toml) | The smallest config: everything is detected. Try this first |
| [ManualOffsets.toml](Configs/ManualOffsets.toml) | A fixed version, a global as an RVA, globals as signatures, and corrected member offsets |
| [ModularGame.toml](Configs/ModularGame.toml) | Globals in different DLLs of a modular build |
| [EncryptedGame.toml](Configs/EncryptedGame.toml) | Name pool and object array layouts set by hand, with a decryption script |

## Decryption

Copy one to `Configs/Decryption/` and set `[Decryption] Script` in the game's config. The hooks are listed under [Decryption](../Docs/EngineConfig.md#decryption). All of these are also translated to C++ for the MDK and the internal SDK, except the `Find` hooks, which only UEDumper needs.

| File | Shows |
|---|---|
| [EncryptedPointers.lua](Decryption/EncryptedPointers.lua) | The object array, class and outer pointers and name indexes, with a key read from the game |
| [EncryptedNames.lua](Decryption/EncryptedNames.lua) | The length in a name's header, and its characters with a repeating key |
| [EncryptedGlobals.lua](Decryption/EncryptedGlobals.lua) | GWorld and GNames stored encrypted, with keys next to them |
| [ClassFields.lua](Decryption/ClassFields.lua) | Members of game classes: pointers, an array with its count, and a vector |
| [FindGlobals.lua](Decryption/FindGlobals.lua) | `Find` hooks that search for globals by signature and check each match |

## Lua

Open one under **Scripts** in UEDumper, or run it with `UEDumperCLI run-lua --process <game> --script <file>`. [Lua](../Docs/Lua.md) describes the API. The member names are those of recent engine versions, so a game on an old or heavily changed engine can lack some of them. Exporting a script tells you which ones, without the game running.

| File | Shows | Exports to C++ |
|---|---|---|
| [Players.lua](Lua/Players.lua) | Every player's name, pawn and location | Yes |
| [NearbyActors.lua](Lua/NearbyActors.lua) | Pawns within 50 m of the local player | Yes |
| [TimeDilation.lua](Lua/TimeDilation.lua) | Writes to the game: slows time to half. For single player | Yes |
| [WatchPlayers.lua](Lua/WatchPlayers.lua) | Prints the number of players every second until you press Stop. Only for **Scripts** in UEDumper, `run-lua` stops it after 5 seconds | No |
| [InspectMemory.lua](Lua/InspectMemory.lua) | The raw memory of an object, marking pointers to objects and code | No |
| [FindSignature.lua](Lua/FindSignature.lua) | How many matches a signature has and which globals they lead to | No |

## C++

Both use `Players.lua` exported to C++. Generate the project, export the script, then copy the example over the generated `Main.cpp`. The [guide](../Docs/Guide.md#7-use-the-dump-in-c) has the commands.

| File | Copy to | Shows |
|---|---|---|
| [MDK/Main.cpp](Cpp/MDK/Main.cpp) | `MDK/Test/Main.cpp` | A separate program that attaches and lists the players every second |
| [InternalSDK/Main.cpp](Cpp/InternalSDK/Main.cpp) | `InternalSDK/Example/Main.cpp` | A DLL inside a Windows game: F5 lists the players, F6 calls game functions, End unloads |

## Automation

[UpdateDump.sh](Automation/UpdateDump.sh) and [UpdateDump.bat](Automation/UpdateDump.bat) dump the running game with every output into a dated folder, for example after a game update.

## Memory provider

[MemoryProvider](MemoryProvider/README.md) has a C++ and a Python server that read the game's memory for UEDumper.
