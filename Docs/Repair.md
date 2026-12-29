# Repairing a dump
When something about a game isn't right, such as an encrypted pointer or a wrong offset, UEDumper pauses the dump instead of giving up. The game stays attached, everything found so far is kept, and after a fix the dump continues.

## The checks
After the engine is set up and before the packages are generated, UEDumper checks what it reads from the game. The checks build on each other, so the first failed one is the thing to fix.

| Check | Passes when |
|---|---|
| Object list | GObjects holds pointers to objects with a vtable in the game. It warns when the objects aren't at the position their own index says |
| Object classes | Following `ClassPrivate` ends at a class whose class is itself, and the list holds these classes. When they are real but missing, GObjects is the wrong list |
| Object names | Names are readable and different from each other, and one is `/Script/CoreUObject` |
| Object outers | Following `OuterPrivate` ends at a package |
| Class hierarchy | `Class` inherits from `Struct`, `Field` and `Object` |
| Struct members | `Vector`, `Color`, `Guid`, `LinearColor` and `Rotator` have their members with the right sizes and offsets. The order may be shuffled |
| Functions | `Actor` has functions with code in the game. This one only warns |

A failed check says what it found, shows raw values from the game, and lists the likely causes by the names used for [member offsets](EngineConfig.md) and [decryption hooks](EngineConfig.md#decryption). A dump also pauses when GNames, GObjects or their layouts aren't found, or when the decryption script has an error.

## In the app
The **Dump paused** screen shows the problem and the checks.

- **Engine config** opens the config, to set an offset or a decryption script.
- **Scripts** in the title bar opens the [script editor](Lua.md#decryption-scripts), to write a decryption script and test it on the running game.
- **Continue** goes on with the changed config.
- **Continue anyway** skips the failed check. The dump may be wrong or incomplete.
- **Copy prompt** copies instructions for an AI agent, with the address of the MCP server and the report. It turns the MCP server on if it is off.
- **Copy report** copies everything known about the problem, for example to send it to someone.

## With an AI agent
Press **Copy prompt** and paste it into an agent such as Claude Code. The agent has to be connected to the [MCP server](Mcp.md); the prompt has the command for Claude Code. It works in these steps:

1. `get_dump_status` returns the problem, the checks and the current decryption script.
2. `find_strings`, `find_references` and `disassemble` find the code in the game that reads the value. `read_memory` and `run_lua` read the memory itself.
3. `test_fix` tries a decryption script, member offsets, addresses of globals or any other engine config setting on the running game. It says which checks pass now, and changes nothing.
4. `apply_fix` saves the fix and continues the dump. If something else is wrong too, the dump pauses again.

A script from `apply_fix` is saved as `Configs/Decryption/<executable>.Repair.lua` and set in the engine config. Your own script isn't changed.

`test_fix` and `apply_fix` take these arguments, alone or together:

| Argument | Does |
|---|---|
| `script` | The whole decryption script in Lua |
| `member_offsets` | Member offsets, such as `{"UObject.ClassPrivate": "0x18"}`; `null` removes one |
| `globals` | RVAs in the main module, such as `{"GObjects": "0x4B08490"}`; `null` removes one |
| `config` | Changes to any setting of the [engine config](EngineConfig.md) as TOML, with only the keys to change |
| `reload_config` | `true` loads the config file again first, after it was edited |

For example, this `config` sets the layout of the name pool instead of detecting it:

```toml
[NamePool]
AutoDetect = false
BlocksOffset = 0x10
EntryStride = 4
```

A wrong key or value is refused, and nothing changes. `get_dump_status` shows the whole current config and where its file is.

## On the command line
A failed check ends `dump` with the report. Two options change that:

```sh
UEDumperCLI dump --process MyGame-Win64-Shipping.exe --repair
UEDumperCLI dump --process MyGame-Win64-Shipping.exe --ignore-checks
```

`--repair` keeps the game attached and starts the MCP server until the dump is fixed, on port 8765 or the one you give (`--repair 9000`). It then finishes the dump and saves the repaired config. `--ignore-checks` goes on when a check fails.

To look at the game's code yourself:

```sh
UEDumperCLI strings --process MyGame-Win64-Shipping.exe --text "object list"
UEDumperCLI references --process MyGame-Win64-Shipping.exe --address +0x4B08490
UEDumperCLI disassemble --process MyGame-Win64-Shipping.exe --address +0x14F0A20
```

`strings` lists the text and the functions that use it, `references` the code and data that use an address, and `disassemble` a whole function, or `--count` instructions. Addresses with `+` are relative to the main module.
