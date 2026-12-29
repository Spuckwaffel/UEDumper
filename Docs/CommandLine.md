# Command line
`UEDumperCLI` sits next to `UEDumper` and shares its `Configs` and `Projects` folders. It runs the same dump and generators without the interface:

```sh
UEDumperCLI processes --filter shipping
UEDumperCLI dump --process OAR-Win64-Shipping.exe --all
UEDumperCLI dump --process 0x730F6 --engine-version 4.27 --gobjects 0x4B08490 --gnames 0x4ACC140 --save-config --sdk
UEDumperCLI generate --project Projects/OAR-Win64-Shipping/OAR-Win64-Shipping.uedproj --mdk --internal-sdk
UEDumperCLI run-lua --process OAR-Win64-Shipping.exe --project Projects/OAR-Win64-Shipping/OAR-Win64-Shipping.uedproj --script Players.lua
UEDumperCLI export-lua --project Projects/OAR-Win64-Shipping/OAR-Win64-Shipping.uedproj --script Players.lua
UEDumperCLI download-config --game "The Finals" --platform Steam --executable Discovery-d.exe
UEDumperCLI find-offsets --process OAR-Win64-Shipping.exe --save-config
UEDumperCLI map-names --process FragPunk.exe --reference Dumps/FragPunk-old --save-config
```

- `dump` attaches to the process (by name, or by PID in decimal or `0x` hex) and loads `Configs/<executable>.toml`, or the file given with `--config`. `--engine-version` (`auto`, or a version whose layout is used as is), `--gobjects`, `--gnames` and `--gworld` are applied on top, and `--save-config` writes them back. It then dumps, saves `Projects/<name>/<name>.uedproj` (`--project` sets the name, `--no-save` skips saving) and writes the requested files.
  Before it writes anything, `dump` checks what it reads from the game and stops with a report when something is wrong. `--repair [PORT]` waits for a fix through the MCP server instead, and `--ignore-checks` goes on. See [Repairing a dump](Repair.md).
- `strings`, `references` and `disassemble` search the game's code for text, for uses of an address, and print the assembly of a function. See [On the command line](Repair.md#on-the-command-line).
- `generate` writes files from a saved project without the game. The project keeps the ProcessEvent index found while dumping, so the internal SDK works offline too.
- `--language cpp|rust|csharp|lua` picks the language of the SDK and MDK that `dump` and `generate` write (default `cpp`). The internal SDK is always C++. See [Rust, C# and Lua](Languages.md).
- `run-lua` runs a Lua script against the game with the [game object API](Lua.md). With `--project` it uses the saved types instead of dumping first. There is no time limit.
- `export-lua` translates a script into C++ (see [Exporting Lua to C++](Lua.md#exporting-lua-to-c)). `--mdk` and `--internal-sdk` pick the targets. Without either, it writes both.
- `find-offsets` searches the game for GNames, GObjects, GWorld, WorldSignificanceManagers, ProcessEvent and DrawTransition, and prints each one with how it was found and whether it matches the config. An offset found in another module, as in modular builds, is printed as `Module+RVA`. `--save-config` writes them into the config. `dump` and `run-lua` search for the ones that neither the config nor the options set, print what they found, and keep it with `--save-config`.
- `download-config` without `--game` lists the engine configs on Dumpspace (`--filter` narrows it). With `--game` it saves that game's config as `Configs/<executable>.toml`, named after `--process` or `--executable`, with its decryption script where the config points. `--platform` picks one when the game has configs for several.
- `map-names` dumps the game and matches it against an older dump that still has the real names, to restore the names the game obfuscates. `--reference` is that dump's Dumpspace folder (`ClassesInfo.json`, `StructsInfo.json`, `FunctionsInfo.json`) or the folder holding it. It writes the name map to `Configs/Names/<executable>.toml` (or `--output`), keeping what the config's current map already has, and prints how many names it found. `--save-config` sets `[Names] Map` in the config, so every later dump uses it. See [Obfuscated names](EngineConfig.md#obfuscated-names).
- Outputs: `--sdk` (`SDK`), `--internal-sdk` (`InternalSDK`), `--mdk` (`MDK`), `--dumpspace`, `--names`, `--objects` (`GObjects.txt`), `--vtables` (`VTables.txt`; both `dump` only, since they read the running game), `--idmap` (`IDAMappings/mappings.idmap`), or `--all`. `--output` changes the folder.
- `--no-size-asserts` and `--no-offset-asserts` leave the `static_assert` checks out of the SDK and the internal SDK. `--no-type-comments` (SDK, internal SDK, MDK), `--no-offset-comments` (SDK, internal SDK) and `--no-function-comments` (SDK, MDK) leave out comments, which makes the headers smaller. The settings in the interface don't change what `UEDumperCLI` writes.
- `--memory-provider HOST:PORT` reads and writes the game's memory through your own provider server instead of the operating system, for `processes`, `dump`, `run-lua` and `find-offsets`. See [Memory providers](MemoryProvider.md).
- Apart from the progress lines, only errors are printed. `--verbose` prints the full log. The exit code is 0 on success, 1 for usage errors and 2 when attaching, dumping or writing fails.
