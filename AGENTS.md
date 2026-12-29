# AGENTS.md

Instructions for AI coding agents working in this repository.

## Project

UEDumper dumps the types of Unreal Engine 4.0 to 6.0 games on Windows and Linux, shows them live and generates C++ projects from them.

Read the document for the area you change first:

| Document | About |
|---|---|
| [Docs/Development.md](Docs/Development.md) | Dependencies, what each source folder holds, RmlUi pitfalls |
| [Docs/EngineConfig.md](Docs/EngineConfig.md) | Game configs, how offsets are found, decryption hooks |
| [Docs/Lua.md](Docs/Lua.md) | The scripting API and the Lua to C++ exporter |
| [Docs/CommandLine.md](Docs/CommandLine.md) | `UEDumperCLI` |
| [Docs/Mcp.md](Docs/Mcp.md), [Docs/MemoryProvider.md](Docs/MemoryProvider.md) | The MCP server and the memory provider protocol |
| [Docs/Guide.md](Docs/Guide.md), [Examples/README.md](Examples/README.md) | What users follow and copy from |

## Structure

- `Source/Core` (`uedumper_core`) is the dumper and has no UI code. `Source/Script` and `Source/Mcp` build on it, and `Source/Apps/Desktop` and `Source/Apps/Cli` are the front ends. Dependencies only point that way.
- A feature belongs in the library, so that both the desktop app and the CLI can use it.
- `Resources/UI`, `Resources/MDK` and `Resources/SDK` are embedded into the executables. The last two are templates for the projects UEDumper generates, so a change there ends up in users' code.
- `Providers` holds what releases ship as separate memory provider downloads. `UEDumper-DMA-Provider.exe` is prebuilt; when it is replaced, update the SHA-256 in its README. `MemhvProvider` is built from `Examples/MemoryProvider/Cpp`.
- `ThirdParty` is vendored. Don't edit or reformat it.
- `Output` holds builds, and also the user's `Configs` and `Projects`. Never delete it or change files in those folders. Work on copies outside the repository.

## Build

```sh
./build.sh                # Linux release
./build.sh debug
./build.sh --windows      # cross-compiles with MinGW-w64
```

On Windows, use `build.bat`. The result goes to `Output/<Platform>/<Configuration>/`. `build.sh` uses 80% of the CPU cores; use `--jobs N` for fewer. Prefer incremental builds and only use `--clean` when the cache is broken.

Replacing `UEDumper` on Linux removes its `cap_sys_ptrace` permission. Tell the user to run `setcap` again after a build.

## Checking changes

There is no test suite. Don't add one unless asked.

- Build what you changed without new warnings.
- `UEDumperCLI generate` and `export-lua` work on a copy of a saved `.uedproj` without a game. Compare the generated files before and after a change, and compile them if the generators or templates changed.
- Check Lua examples with `export-lua` and C++ examples by building them in a generated project.
- Don't start the desktop app, attach to a running game or write to its memory unless the user asked for it.
- Say what you checked and what still needs a live game.

## Code style

- C++23. `.clang-format` has the layout: tabs, Allman braces, no column limit. Format only the lines you changed, with `git clang-format`.
- Use descriptive names, `const auto` for values that don't change and early returns. Put blank lines between separate steps.
- Don't add code comments unless asked.
- Report failures with `std::expected<T, std::string>` where the surrounding code does, with a message that tells the user what went wrong. Log with the existing `Logger`.
- Reuse what is there before writing a helper. Keep changes small and leave unrelated code alone.
- Code must build with GCC, MinGW-w64 and MSVC. Keep platform code in the `*Linux.cpp` and `*Windows.cpp` files.

## Rules that are easy to break

- **Don't guess offsets or layouts.** Engine member offsets, strides and padding come from the engine's sources or from detection on real games.
- **Read game memory through `Process`** and engine values through the decryption layer. Reading around it breaks encrypted games and memory providers.
- **Game-specific values go into the game's config or decryption script**, not into the source.
- **Decryption exists twice:** hooks run as Lua in UEDumper and are translated to C++ for the MDK and the internal SDK. A new hook or `Bits` function needs both.
- **The MDK and internal SDK templates mirror `Source/Core`** for reading names and objects. When one changes, check the others.
- **UI work happens on the UI thread.** `Session` runs long jobs on a worker thread and hands back the result.
- **Existing projects and configs must keep loading** when their format changes.

## Documentation

When behavior the user sees changes, update the matching file in `Docs`, plus the README, the CLI's `--help` and the examples if they mention it. Write plainly, for users rather than as a work log.

## Git

- Use short commit subjects that start with a verb, such as "Add a guide and more examples".
- Never commit dumps, `.uedproj` files, real game configs or credentials.
- Commit and push only when asked. Never push tags on your own, because a `v*` tag builds and publishes a release.
