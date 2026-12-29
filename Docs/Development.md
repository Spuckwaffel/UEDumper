# Development

## Dependencies
| Package | Where | Used for |
|---|---|---|
| RmlUi 6.3 | `ThirdParty/RmlUi` (core, debugger, SDL platform and OpenGL 3 renderer) | Interface |
| SDL3 | System on Linux, downloaded on Windows | Window, input, clipboard |
| FreeType | System on Linux, downloaded on Windows | Font rendering for RmlUi |
| zlib 1.4 | System on Linux, downloaded on Windows | Packing the files of Dumpspace uploads |
| stb_image | `ThirdParty/stb` | Loading PNG images |
| nlohmann/json | `ThirdParty/nlohmann` | Sample data and MCP messages |
| toml++ 3.5.1 | `ThirdParty/toml++` | Settings and engine configs |
| Lua 5.4.9 | `ThirdParty/Lua` | Scripting |
| sol2 3.5.0 | `ThirdParty/sol` | C++ bindings for Lua |
| cpp-httplib 0.70.0 | `ThirdParty/httplib` | HTTP for the MCP server |
| Capstone 5.0.6 | Downloaded by CMake | Decoding the game's code when ProcessEvent is searched through `ACharacter::execCanJump` |
| AES | `ThirdParty/AES` | Carried over for the dumper port |
| Inter 4.1, JetBrains Mono 2.304 | `Resources/UI/Fonts` (SIL OFL) | Text and code |
| Font Awesome Free 6.7.2 (Solid) | `Resources/UI/Fonts/FontAwesome-Solid.ttf` (SIL OFL) | Icons |

On Linux the window opens on native Wayland when available and falls back to X11.

The vendored RmlUi has one change: `DataViewFor` sorts before the other views on the same element depth (`ThirdParty/RmlUi/Source/Core/DataViewDefault.cpp`). Without it, shrinking a nested list updates bindings of rows that are about to be removed and logs "Data array index out of bounds".

## Layout
The dumper itself lives in `Source/Core`, built as the static library `uedumper_core` with no UI code. `Source/Script` (`uedumper_script`) and `Source/Mcp` (`uedumper_mcp`) build on it, and front ends under `Source/Apps` link against all three.

| Folder | Contents |
|---|---|
| `Source/Core/Base` | Logger and platform helpers |
| `Source/Core/System` | `Process`: lists and finds running processes, attaches to one, lists its modules, keeps track of the ones that belong to the game (the main module and, in modular builds, the `<Target>-*` DLLs), and reads and writes its memory. `ProcessLinux.cpp` uses `/proc` and `process_vm_readv`/`writev`, `ProcessWindows.cpp` uses Toolhelp and `Read`/`WriteProcessMemory`. `BytePattern` and `PatternScanner` find signatures in a module's code (the main module unless an offset names another) (PE `.text` or executable ELF segments). `Http` sends web requests with WinHTTP on Windows and libcurl on Linux, and `Gzip` packs data with zlib |
| `Source/Core/Engine` | `EngineVersion`, `EngineConfig` (the per-game `.toml` file), `Decryption` (the override layer every read goes through) and `Engine`, which resolves GNames and GObjects, runs detection, computes the member offsets and owns the name pool and object array |
| `Source/Core/Layout` | Member offsets per engine type, one file each (`ObjectOffsets`, `StructOffsets`, `FieldOffsets`, `PropertyOffsets`, ...), computed by `MemberOffsets::Compute` with `RecordBuilder` for MSVC or Itanium padding |
| `Source/Core/NamePool` | `FName`, `NamePoolLayout` and `NamePool`: resolves names from FNamePool (4.23 and later) or the older chunked name array, with a cache and an optional decryptor |
| `Source/Core/ObjectArray` | `ObjectArrayLayout` and `ObjectArray`: reads GObjects, chunked or flat, packed items, chunk padding and an XOR key on the objects pointer |
| `Source/Core/Objects` | Views over remote objects: `UObject`, `UField`, `UStruct`, `UClass`, `UScriptStruct`, `UFunction`, `UEnum` |
| `Source/Core/Properties` | `FField`, `FFieldClass`, `Property` (UObject-based before 4.25, FField-based after) and one view per property type, such as `ArrayProperty` and `StructProperty` |
| `Source/Core/Detection` | Auto-detection of the object array, name pool and FName flags, `MemberDetection`, which finds the member offsets on the live objects, and `OffsetFinder`, which searches the game for GNames, GObjects, GWorld, ProcessEvent and DrawTransition |
| `Source/Core/Repair` | `EngineChecks` (checks what is read from the game before the packages are generated) |
| `Source/Core/Code` | `CodeSearch` (strings, references and functions in the main module) and `CodeReport` (prints them) |
| `Source/Core/Reflection` | The dumped model: `Package`, `Struct`, `Member`, `Enum`, `Function`, `FieldType`, and `Database`, which links types across packages, fills gaps with padding members and tracks user overrides |
| `Source/Core/Dump` | `PackageGenerator` (walks GObjects into the database), `TypeResolver` (property to C++ type), predefined structs, the FName and struct definition dumps, and `DumpProgress` for progress and cancelling |
| `Source/Core/Export` | SDK, MDK and Dumpspace generators with the package sorter and the shared `BasicType` definitions |
| `Source/Core/Export/Languages` | The SDK and MDK in Rust, C# and Lua: `TypeModel` (the dump as language-neutral types), one writer per language and `LanguageGenerator`. The project files come from `Resources/Languages` |
| `Source/Core/Lua` | `LuaSyntax` (parser for the exportable subset) and `DecryptionTranslator` (turns a decryption script into C++, Rust, C# or Lua, with one `DecryptionDialect` per language) |
| `Source/Core/Live` | Live editor backend: `LiveMemory` (refreshed memory blocks), `ValueReader` and value views, container readers and layouts |
| `Source/Core/Project` | `ProjectFile`: saves and loads `.uedproj` projects with the engine config, names and packages |
| `Source/Script` | `ScriptEngine`: Lua state and the time limit. `ProcessBindings` (the `Process` table), `DecryptionScript` (loads the `[Decryption]` hooks), `GameBindings` (game objects typed by the dump) and `GameTypes` (member lookup shared with the exporter) |
| `Source/Script/Export` | `CppExporter` (type checks a script against the dump and writes MDK or internal SDK C++) and `DecryptionExporter` (describes the engine's hooks to `DecryptionTranslator`) |
| `Source/Script/Repair` | `DumpRepair` (sets the engine up in steps, and describes, tests and applies fixes) |
| `Source/Mcp` | `McpServer` (JSON-RPC over HTTP, tool registry, main-thread queue) and `McpTools`, `RepairTools` and `CodeTools` (the tools in [Mcp.md](Mcp.md)) |
| `Source/Apps/Desktop` | The RmlUi app, built as `UEDumper`: `Main.cpp`, `Interface.*`, `State.*`, `Session.*` (engine config, engine, database and background jobs), `Workspace.*` (the view of the dumped packages), `Settings.*`, `Automation.*` (script engine and MCP server) |
| `Source/Apps/Cli` | The command line tool, built as `UEDumperCLI` |
| `Source/Apps/Desktop/Platform` | SDL3 window, OpenGL 3 context and the RmlUi system and render interfaces |
| `Source/Apps/Desktop/Windows` | One file per part of the screen: `MenuBar`, `HelloWindow`, `DumpWindow`, `EditorWindow`, `LiveWindow`, `Palette`, `ProcessPicker`, `ProjectPicker`, `EngineConfigDialog`, `DumpspaceUploadDialog`, `LogWindow` |

In the desktop app, `Interface.*` holds the RmlUi context, fonts, the `app` data model, the main document and global keys and clicks. `State.*` is shared by the screens: current screen, open dialog, project, the attached process, toast and the progress dialog. `Session.*` runs dumps, exports and project loads on a worker thread and hands the result back on the UI thread. `Workspace.*` turns the dumped database into the rows the editor shows.

Planned folders, each created when its first code lands:

| Folder | Contents |
|---|---|
| `Data/Configs` | Example engine configs |
| `Data/Scripts` | Example Lua scripts, such as decryption callbacks |

Desktop-only assets stay in `Resources`:

| Folder | Contents |
|---|---|
| `Resources/UI/Documents` | RML markup: `Main.rml` with `Parts`, `Screens` and `Dialogs` |
| `Resources/UI/Styles` | RCSS: `Theme` (colour variables per theme), `Base`, `Controls`, `Shell`, `Screens`, `Editor`, `Live`, `Dialogs` |
| `Resources/UI/Fonts` | Inter and JetBrains Mono for text, Font Awesome Solid for icons |
| `Resources/MDK` | The MDK project template (library, test program, CMake files and build scripts), copied from MDK-Lib and built into the executable |

Icons are Font Awesome glyphs written as character references, for example `<span class="icon icon-13">&#xf002;</span>` for the magnifying glass. `.icon` sets the font and the box size, and the glyph takes the element's `color`. Elements that draw a glyph with `decorator: text(…)`, such as checked checkboxes and the select arrow, set the Font Awesome font themselves.

Each window binds its own data model variables and event callbacks in `Bind()`. The markup refers to them with `{{variable}}`, `data-if`, `data-for`, `data-class-*` and `data-event-*`.

`Main.rml` pulls in the other markup files with `<include src="…"/>`, which `Interface` replaces with the file's contents before loading the document. Relative paths inside the included files are resolved from `Main.rml`.

## Notes on RmlUi
- Sizes use `dp`, which scales with the display scale.
- Text directly inside a `display: flex` element isn't laid out. Wrap it in a `<span>`, or keep text-only cells `display: block`.
- A `flex: 1` input inside a column flex box collapses to zero height, so fields set `flex: none` on their inputs.
- `<button>` is a plain element. Disabled buttons use the `disabled` attribute, which the styles match with `[disabled]` and which turns off pointer events.
- Colours with alpha are written as 8-digit hex, because `rgba()` in RCSS takes its alpha as 0–255.
- Rows inside `data-for` are reused when the list changes, and their hidden controls can send `change` events for the new row. `LiveWindow` only accepts a value change when the row currently shows that kind of control.
