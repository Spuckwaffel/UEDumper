<h1 align="left">UEDumper - Unreal Engine Dumper<br /><img src="Resources/UEDumper.png?raw=true" alt="Logo" height="250px" align="right" /></h1>

<p align="left">
  <img src="https://img.shields.io/github/license/Spuckwaffel/UEDumper" alt="License">
  <img src="https://img.shields.io/github/stars/Spuckwaffel/UEDumper" alt="Stars">
  <img src="https://img.shields.io/github/forks/Spuckwaffel/UEDumper" alt="Forks">
  <img src="https://komarev.com/ghpvc/?username=UEDumper&label=Views" alt="Views">
</p>
<p>UEDumper is an all-in-one dumper for Unreal Engine 4.0 to 6.0 on Windows and Linux. Its live editor shows the dumped types at runtime and can modify the game's memory. Version 2 is a full rewrite of the original <a href="https://github.com/Spuckwaffel/UEDumper">UEDumper</a> by Spuckwaffel.</p>
<p><a href="#features">Features</a> &bull; 
  <a href="#getting-started">Getting Started</a> &bull; 
  <a href="#support-for-your-game">Your Game</a> &bull; 
  <a href="#usage">Usage</a> &bull; 
  <a href="#documentation">Documentation</a> &bull; 
  <a href="#building">Building</a> &bull; 
  <a href="#contributing">Contributing</a> &bull; 
  <a href="#license">License</a> &bull; 
  <a href="#showcase">Showcase</a> &bull; 
  <a href="https://discord.gg/KQrEsbJ7cH">Discord</a>
</p>
<h2>Features</h2>
<ul>
<li>GUI built with RmlUi, with a dark and a light theme.</li>
<li>Supports Unreal Engine 4.0 to 6.0 without changes to the code. The engine version and member offsets are detected automatically, so even games with a modified engine usually dump without any manual work.</li>
<li>Runs on Windows and Linux, including games running under Wine or Proton.</li>
<li>Automatically finds GNames, GObjects, GWorld, ProcessEvent and DrawTransition.</li>
<li>One engine config file per game instead of recompiling. Configs other users uploaded to Dumpspace can be downloaded and used directly.</li>
<li>Lua decryption scripts for games that encrypt pointers, indexes or names. They are translated to C++ for the MDK and the internal SDK, and to Rust, C# or Lua for an MDK in that language.</li>
<li>SDK generator and editor.</li>
<li>Internal SDK: a CMake project for a DLL inside the game, with every function callable through ProcessEvent.</li>
<li>MDK: a CMake project that reads the game from another process, built on <a href="https://github.com/xVoidie/MDK-Lib">MDK-Lib</a>.</li>
<li>Live editor that reads and writes the game's memory.</li>
<li>Support for Dumpspace, IDA mappings, and FName, GObjects and vtable dumps.</li>
<li>Lua scripting against the running game with a built-in script editor, and an exporter that turns scripts into C++ for the MDK and the internal SDK.</li>
<li>Checks each dump and pauses it when something is wrong, with the likely cause. You, or an AI agent over MCP, can fix it on the running game and continue. See <a href="Docs/Repair.md">Repairing a dump</a>.</li>
<li>Command line tool and an MCP server for automation.</li>
</ul>
<h2>Getting Started</h2>
<p>For most games, UEDumper finds everything it needs automatically: attach to the game, keep the engine version on <strong>Auto</strong> and dump. You only have to reverse the game yourself when it hides the information listed below.</p>
<ol>
<li>UE Version
<ul>
<li>Keep it on <strong>Auto</strong>. UEDumper detects the version and gets the member offsets from the game itself, so it doesn't rely on the presets for that version.</li>
<li>Only set a version manually if Auto doesn't work for your game. The presets for that version are then used as they are, and they can still be off for your game's build, so you might have to fix some members in the engine config.</li>
</ul>
</li>
<li>&nbsp;Offsets or signatures<br />
<ul>
<li>GObjects, GNames, GWorld, ProcessEvent and DrawTransition are found automatically when the config leaves them empty.</li>
<li>Encrypted globals aren't found this way. Set them as RVAs or signatures, or find them with <code>Find</code> hooks in the decryption script. Here is a <a href="https://www.youtube.com/watch?v=Iyie3LD9W8Y">link</a>&nbsp;for help getting the GWorld offset.</li>
</ul>
</li>
<li>Decryption
<ul>
<li>Some games encrypt FNames, object pointers or indexes. You have to find the decryption and write it as a Lua script.</li>
<li>If there is no encryption, you can ignore this.</li>
</ul>
</li>
<li>Game settings
<ul>
<li>There are a few options that change the internal structs of the Engine (CasePreservingName, OutlineNumber, ShortPropertySizes, ...). They are set in the engine config.</li>
<li>Games that change the internal structs of the Engine (e.g. Fortnite or PUBG) are mostly handled by Auto. If a member is still wrong, you can override it in the engine config.</li>
</ul>
</li>
</ol>
<p>&nbsp;</p>
<h2>Support for your game</h2>
<p>Everything UEDumper knows about a game lives in <strong>Configs/&lt;executable&gt;.toml</strong> next to the executable. The engine config dialog creates it, and the full format is described in <a href="Docs/EngineConfig.md">Docs/EngineConfig.md</a>.</p>
<p style="padding-left: 40px;"><span style="text-decoration: underline;">UE Version and Game settings</span></p>
<p style="padding-left: 40px;">In the <strong>[Engine]</strong> section, keep <code>Version = "Auto"</code> or set a version from 4.0 to 6.0 to use its layout as is. The options for specific internal structs of the engine (<code>CasePreservingName</code>, <code>OutlineNumber</code>, <code>ShortPropertySizes</code>, the ABI) are set there too.</p>
<p style="padding-left: 40px;">Single member offsets go into <strong>[MemberOffsets]</strong> (for example <code>"UObject.ClassPrivate" = 0x10</code>) and always take priority over what UEDumper detects.</p>
<p style="padding-left: 40px;"><span style="text-decoration: underline;">Offsets or signatures</span></p>
<p style="padding-left: 40px;">In <strong>[Offsets]</strong>, every global is either an RVA (<code>Rva = 0x4B08490</code>) or a byte signature with how to resolve it, relative to the main module or, in modular builds, to the DLL named by <code>Module</code>. Leave them out to let UEDumper search for them. What it finds is saved into the config. <em>Find offsets</em> in the dialog searches for all of them right away.</p>
<p style="padding-left: 40px;"><span style="text-decoration: underline;">Decryption</span></p>
<p style="padding-left: 40px;">Point <strong>[Decryption] Script</strong> at a Lua file in <code>Configs</code>. The script fills the <code>Decrypt</code> table with hooks for the values it decrypts (<code>GObjects.Objects</code>, <code>UObject.ClassPrivate</code>, <code>FName.Character</code>, ...), and can find encrypted globals with <code>Find</code> hooks. Every read the dumper makes goes through these hooks, and generating the MDK or the internal SDK translates them to C++. The hooks and the supported Lua subset are listed in <a href="Docs/EngineConfig.md#decryption">Docs/EngineConfig.md</a>.</p>
<p style="padding-left: 40px;"><span style="text-decoration: underline;">Reading and writing memory</span></p>
<p style="padding-left: 40px;">The default implementation uses <code>ReadProcessMemory</code> / <code>WriteProcessMemory</code> on Windows and <code>process_vm_readv</code> / <code>process_vm_writev</code> on Linux. If your game's anticheat needs a custom read write routine, add it in <strong>ProcessWindows.cpp</strong> or <strong>ProcessLinux.cpp</strong> (Source/Core/System). On Linux, attaching to another user's process needs root or <code>CAP_SYS_PTRACE</code>, and with <code>kernel.yama.ptrace_scope</code> above 0 also to processes UEDumper didn't start.</p>
<p style="padding-left: 40px;"><span style="text-decoration: underline;">Modifying the engine</span></p>
<p style="padding-left: 40px;">Manually defined Unreal Engine types (<code>FName</code>, <code>TArray</code>, <code>TMap</code>, <code>TSet</code>, the delegates and so on) are in <strong>PredefinedStructs.cpp</strong> (Source/Core/Dump), and their C++ definitions in <strong>BasicType.cpp</strong> (Source/Core/Export). Changes for a specific game should go into its engine config first.</p>
<h2>Internet use</h2>
<p>UEDumper has no telemetry, update check or account. It only connects to the internet for two Dumpspace features. Both are off until you allow them, under <em>Help &rarr; About &amp; settings &rarr; Dumpspace</em> or in the question that appears when you first use one.</p>
<ul>
<li><strong>Config downloads</strong> get the game list and the configs other users uploaded from <code>raw.githubusercontent.com</code>. A decryption script that comes with a config is run by UEDumper and can read and write the game's memory, so only use configs from people you trust.</li>
<li><strong>Uploads</strong> get the same game list, and send the files listed in the upload window to <code>dumpspace-uploader.voidie-dumpspace.workers.dev</code> once you press <em>Upload</em>. The service sees your IP address and publishes the files and the name you enter on Dumpspace and GitHub.</li>
</ul>
<p><code>UEDumperCLI download-config</code> downloads without asking, since you run it for that. The MCP server is off by default and only listens on your own PC, and a memory provider is only used at the address you enter.</p>
<h2>Usage</h2>
<p>Once the game is running, you can start. Here is a short overview of the tool. The <a href="Docs/Guide.md">guide</a> goes through it step by step.</p>
<ol>
<li>Hello window
<ul>
<li>Enter a project name. <em>Change</em> lets you pick another one later. Generated files and the saved project go into Projects&rarr;project name next to the executable.</li>
<li><em>Find</em> attaches to the game by executable name, or by PID in hex or decimal. The list button next to it shows the running processes and can be filtered and sorted.</li>
<li>After attaching, UEDumper loads the game's engine config. <em>Change</em> picks another process. Without a config, you can dump right away, download one from Dumpspace, or enter the values yourself with <em>Set up</em>.</li>
<li><em>Dump game</em> finds the engine version and offsets the config doesn't have, sets up the engine, checks the names, groups the objects into packages and opens the editor.</li>
<li>You can also load any existing project (.uedproj file) to skip the dumping part. The live editor isn't available then (OFFLINE MODE), but you can still browse, edit and generate everything.<br /><br /></li>
</ul>
</li>
<li>Package windows
<ul>
<li>Once the dump is complete you get a list of all packages. Clicking a package opens it, and every struct, class, enum and member type can be clicked to jump to it. <strong>Alt &larr;/&rarr;</strong> moves through a tab's history.</li>
<li><strong>Ctrl K</strong> searches every object.</li>
<li>Unknown bytes can be defined and named with <em>Define</em> and <em>Name</em>. The changes are saved with the project.</li>
<li>The Project menu saves the project and generates the SDK, internal SDK and MDK (<em>Generate SDK or MDK</em>, where you also pick the language), Dumpspace files, IDA mappings and the FName dump. The GObjects and vtable dumps need the game attached. Right-clicking a package saves just that package as a header.</li>
</ul>
</li>
<li>Generated files
<ul>
<li><strong>SDK</strong>: headers with every type and the functions as commented signatures.</li>
<li><strong>Internal SDK</strong>: a CMake project for a library loaded inside the game: a DLL for Windows games (<code>build.sh</code> cross-compiles with MinGW-w64, <code>build.bat</code> uses MSVC) or a shared object for native Linux games (<code>build.sh --linux</code>). Every function is callable and goes through ProcessEvent, with its parameter struct checked by <code>static_assert</code>. <code>SDK/Basic.cpp</code> adds <code>FindObject</code>, <code>GetName</code>, <code>IsA</code> and <code>FName::ToString</code>.</li>
<li><strong>MDK</strong>: a CMake project with the MDK library, the generated packages and an <code>MDKTest</code> program that attaches to the game and prints the world, the actors, the player and its location.</li>
<li><strong>Rust, C# and Lua</strong>: the SDK and MDK can also be written in these languages, each in its own folder. See <a href="Docs/Languages.md">Docs/Languages.md</a>.</li>
<li><strong>Dumpspace</strong>: the JSON files for <a href="https://dumpspace.spuckwaffel.com">Dumpspace</a>, with the engine config and decryption script for an optional config upload. <em>Upload to Dumpspace</em> in the Project menu sends them to Dumpspace, which opens a public pull request for them, so no GitHub account is needed. The engine config and the decryption script each have a checkbox, and the script is only sent when you check it. Pick the game from Dumpspace's list for an update, or type its name for a new game, which also needs a JPEG for its thumbnail. The dialog follows the pull request until it's merged or turned down, and remembers your uploader name.</li>
<li><strong>IDA mappings</strong>: <code>IDAMappings/mappings.idmap</code> with every type, the globals, the vtables and the native function of every UFunction, for the IDA exec-functions importer plugin.</li>
</ul>
</li>
<li>Live editor
<ul>
<li>The live editor starts from the title bar while the game is attached. Add an inspector for a UObject address, or for an offset from the engine config that points to a UObject (such as GWorld). With an offset, the inspector follows the new world whenever the world changes.</li>
<li>Values refresh every 0.5 s. Numbers, bools, bitfields and enums can be edited and are written to the game right away.</li>
<li><em>Find path</em> searches the dumped structs for member chains from the inspected class to a member name.</li>
</ul>
</li>
<li>Lua, command line and MCP
<ul>
<li><em>Scripts</em> in the title bar is an editor that runs Lua scripts against the game, with its objects typed by the dump. A script can run until you stop it, and can be exported to C++ for the MDK and the internal SDK. See <a href="Docs/Lua.md">Docs/Lua.md</a>.</li>
<li><code>UEDumperCLI</code> runs the same dump and generators without the interface. See <a href="Docs/CommandLine.md">Docs/CommandLine.md</a>.</li>
<li><em>Help &rarr; About &amp; settings &rarr; MCP server</em> starts a local MCP server, so tools like Claude Code can inspect and dump the game. See <a href="Docs/Mcp.md">Docs/Mcp.md</a>.</li>
<li><em>Help &rarr; About &amp; settings &rarr; Memory provider</em> sends every memory read and write to your own local server, so a driver or DMA card can do the reading. See <a href="Docs/MemoryProvider.md">Docs/MemoryProvider.md</a>.</li>
</ul>
</li>
<li>Settings
<ul>
<li><em>Help &rarr; About &amp; settings &rarr; SDK and MDK</em> turns the <code>static_assert</code> checks and the comments in generated files on or off.</li>
<li>The theme, the log level, the MCP server and the SDK and MDK settings are saved to <code>UEDumper.toml</code> next to the executable whenever they change.</li>
<li><strong>F8</strong> toggles the RmlUi debugger.</li>
</ul>
</li>
</ol>
<p>&nbsp;</p>
<h2>Documentation</h2>
<ul>
<li><a href="Docs/Guide.md">Guide</a>: from the first dump to decryption, Lua scripts and your own C++ program, with troubleshooting.</li>
<li><a href="Examples/README.md">Examples</a>: configs, decryption scripts, Lua scripts and C++ programs to start from.</li>
<li><a href="Docs/EngineConfig.md">Engine config</a>: the config file, how the offsets are found, and decryption.</li>
<li><a href="Docs/CommandLine.md">Command line</a>: every <code>UEDumperCLI</code> command and option.</li>
<li><a href="Docs/Lua.md">Lua</a>: the scripting API and exporting scripts to C++.</li>
<li><a href="Docs/Languages.md">Rust, C# and Lua</a>: the SDK and MDK in other languages.</li>
<li><a href="Docs/Repair.md">Repairing a dump</a>: what is checked, and how to fix a paused dump.</li>
<li><a href="Docs/Mcp.md">MCP server</a>: the tools it offers.</li>
<li><a href="Docs/MemoryProvider.md">Memory provider</a>: ready-made providers for DMA cards and memhv, and the protocol for your own, with C++ and Python examples.</li>
<li><a href="Docs/Development.md">Development</a>: dependencies, source layout and notes on RmlUi.</li>
</ul>
<h2>Building</h2>
<p>You need CMake 3.28+, Ninja and a C++23 compiler.</p>

```sh
./build.sh debug                # Linux
./build.sh debug --windows      # Windows, cross-compiled with MinGW-w64
build.bat debug                 # Windows with MSVC
```

<p><code>build.sh --fetch-deps</code> builds the pinned SDL3, FreeType and zlib instead of the installed ones. The output goes to <code>Output/&lt;Platform&gt;/&lt;Configuration&gt;/</code>. The interface files are embedded into <code>UEDumper</code>, so the executable runs on its own.</p>
<h2>Releases</h2>
<p>Every push to the main branch and every pull request builds the Linux and Windows versions. The finished packages are kept for 14 days under <em>Actions &rarr; Build</em>.</p>
<p>Pushing a tag such as <code>v2.0.0</code>, or running the <em>Release</em> workflow under Actions with a new tag, builds both versions and puts them on the Releases page. A tag with a dash, such as <code>v2.0.0-beta.1</code>, becomes a pre-release.</p>
<h2>Contributing</h2>
<p>Contributions are welcome. Please keep pull requests focused, follow the existing code style and don't rewrite large parts of the code base.</p>
<p>&nbsp;</p>
<h2>Thank you</h2>
<p>This project is based on <a href="https://github.com/Spuckwaffel/UEDumper">UEDumper</a> by Spuckwaffel, who spent a lot of free time on it and released it to the public entirely free.</p>
<p>From the original: special thanks to Blue Fire for the idea, help and suggestions, and to guttir14 (and all contributors to UnrealDumper-4.25) and CorrM (and all contributors to Unreal-Finder-Tool), whose projects were used as a reference.</p>
<p>Use this for personal use only. It was made for research purposes and should not be used for anything malicious.</p>
<p>&nbsp;</p>
<h2>License</h2>
<p>This project is licensed under the terms of the MIT license.</p>
<h2>Showcase</h2>
<p><a href="https://www.youtube.com/watch?v=DUGL_fD71Fg">A YouTube video showing the original UEDumper on the game Only UP</a></p>
<p>Join the <a href="https://discord.gg/KQrEsbJ7cH">Discord</a> for questions and help.</p>
