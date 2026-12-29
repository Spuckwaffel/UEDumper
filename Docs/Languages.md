# Rust, C# and Lua

The SDK and the MDK can be written in C++, Rust, C# or Lua. In UEDumper, pick the language under **Project &rarr; Generate SDK or MDK**. On the command line, add `--language rust`, `csharp` or `lua`:

```sh
UEDumperCLI generate --project Projects/MyGame/MyGame.uedproj --mdk --language rust --output MyGame
```

Each language has its own folder, such as `SDK-Rust` or `MDK-CSharp`, so they can exist next to each other. Generating again replaces the whole folder, so keep your own code somewhere else.

| | Rust | C# | Lua |
|---|---|---|---|
| SDK | A library crate | A class library | Tables with offsets, sizes and enum values |
| MDK | A library crate and `mdktest` | A class library and `MDKTest` | `MDK.lua` and `Test.lua` |
| Needs | Rust 1.77 or newer | .NET 8 SDK or newer | LuaJIT for the MDK, Lua 5.1 or newer for the SDK |

The MDKs run on Windows and Linux and read the game from outside, like the C++ one. On Linux the program that reads, so `luajit` or `dotnet` too, needs the same `setcap` as UEDumper.

## What only C++ has

The internal SDK and exported Lua scripts.

Members that have no form in the chosen language, such as delegates, `FText` and soft pointers, are bytes of the right size, with the C++ type in a comment.

## Encrypted games

When the config has a decryption script, the MDK gets it translated to its own language, in `src/decryption.rs`, `Unreal/Decryption.cs` or `Unreal/Decryption.lua`. Everything works as in a game without encryption: objects, names and encrypted members are decrypted when they are read.

- What a script may use is the same for every language and is listed under [Decryption in the MDK and the internal SDK](EngineConfig.md#decryption-in-the-mdk-and-the-internal-sdk). A script outside of that fails the MDK with the line and the reason.
- Encrypted members can only be read. C# leaves out their setters, and Lua reports an error. In Rust, `write` writes the decrypted value back, so don't use it on objects with encrypted members.
- Members the script locates are functions: `GetRelativeLocation`, `GetComponentToWorld` and `GetComponentSpaceTransforms`, each with a variant that ends in `Address`, `GetRefSkeletonAddress`, and `GetPlayerName`. In Rust they belong to the pointer, for example `component.cast::<USceneComponent>().GetRelativeLocation()`.
- Where the engine stores names in 4 bytes, as Fortnite does, an encrypted `FName` stays encrypted until you turn it into text, because its number isn't in those 4 bytes.
- The SDKs have no decryption. They only describe the types.

## Rust

```sh
cd MyGame/MDK-Rust && cargo run --bin mdktest -- MyGame-Win64-Shipping.exe
```

```rust
use mdk::*;

fn main() {
    memory::attach("MyGame-Win64-Shipping.exe").unwrap();
    let runtime = Runtime::new().unwrap();

    for pawn in runtime.find_objects::<APawn>() {
        println!("{}", runtime.name_of(pawn));

        if let Some(root) = read_member!(pawn, AActor, RootComponent) {
            let location = read_member!(root, USceneComponent, RelativeLocation).unwrap();
            println!("  {} {}", { location.X }, { location.Y });
        }
    }
}
```

`pointer.read()` copies a whole object, with the members of its base classes. `read_member!(pointer, Class, Member)` reads one member; `Class` is the one that declares it. Bitfields are methods. The structs are packed, so put braces around a member to print it. The compiler checks every size and offset, unless you turn the asserts off in the settings. Large games take a while: about a minute and 9 GB of memory for the 54,000 types of Fortnite, 15 seconds and 3 GB for a common game.

## C#

```sh
cd MyGame/MDK-CSharp/Test && dotnet run -- MyGame-Win64-Shipping.exe
```

```csharp
using Unreal;

Memory.Attach("MyGame-Win64-Shipping.exe");
var runtime = new Runtime();

foreach (var pawn in runtime.FindObjects<APawn>())
    Console.WriteLine($"{runtime.NameOf(pawn)} {pawn.RootComponent?.RelativeLocation.X}");
```

Classes are C# classes with a property for each member. An object copies its memory when you read the first property and keeps that copy; `Refresh()` reads it again. Setting a property writes to the game. Structs are C# structs with the same layout as in the game.

## Lua

```sh
luajit MyGame/MDK-Lua/Test.lua MyGame-Win64-Shipping.exe
```

```lua
local MDK = dofile("MyGame/MDK-Lua/MDK.lua")
assert(MDK.attach("MyGame-Win64-Shipping.exe"))

for _, pawn in ipairs(MDK.findObjects("APawn")) do
    local root = pawn.RootComponent
    print(pawn:GetName(), root and root.RelativeLocation.X)
end
```

Every member is read from the game when you use it, and setting one writes to the game. Arrays, maps and sets become Lua tables, so keep one in a local instead of reading it again in a loop. A null object is `nil`, and `false` inside an array. Maps are lists of `{ Key = ..., Value = ... }`.

The SDK is for scripts in other tools, for example Cheat Engine or your own host:

```lua
local SDK = dofile("MyGame/SDK-Lua/SDK.lua")
print(SDK.AActor.RootComponent, SDK.size("AActor"), SDK.ENetRole.ROLE_Authority)
```

## The SDK inside the game

The Rust and C# SDKs are for code that already runs inside the game. They have the same types as the MDK, and following a pointer or an array reads the process's own memory. A bad address crashes the game there.
