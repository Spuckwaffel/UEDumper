# Engine config
Each game gets one `.toml` file describing its engine. Everything except `Offsets` is optional and falls back to the defaults for the version. `EngineConfig::Save` writes all values out.

```toml
[Engine]
Version = "Auto"          # "Auto" detects it in the game and finds the member offsets; "4.0" to "6.0" uses that version's layout as is
DetectedVersion = "5.3"   # written with Auto: the version found last, used when generating from a saved project
BaseLayout = "5.0"        # written with Auto instead when the game has no version string: the layout detection starts from
DetectionDone = true      # written with Auto once the layouts and member offsets were found; dumping reuses them instead of searching again
Abi = "msvc"              # or "itanium"
CasePreservingName = false
OutlineNumber = false      # 4-byte FNames; also on when [MemberOffsets] puts FName.Number on FName.ComparisonIndex
ShortPropertySizes = false  # 16-bit ArrayDim and ElementSize (Sea of Thieves); detected with Auto
ProcessEventIndex = -1    # UObject vtable index of ProcessEvent for the internal SDK; -1 finds it in the game
DrawTransitionIndex = -1  # UGameViewportClient vtable index of DrawTransition; -1 finds it in the game

[Offsets.GNames]
Rva = 0x8A0B840
Module = "Returnal-Core-Win64-Shipping.dll"  # optional, for modular builds: the module the RVA or signature is relative to; left out means the main module

[Offsets.GObjects]
Signature = "48 8B 05 ? ? ? ? 48 8B 0C C8"
Resolve = "relative"      # rip-relative: match + DisplacementOffset, then + InstructionSize
DisplacementOffset = 3
InstructionSize = 7
Add = 0x10                # optional: added to the address the signature leads to, also with Resolve = "direct"
Sub = 0x0                 # optional: subtracted from it

[Offsets.GWorld]
Ignore = true             # never searched for, e.g. when the game encrypts it; Find offsets skips it too

[NamePool]
AutoDetect = true
Kind = "pool"             # FNamePool (4.23+), or "legacy-flat", "legacy-chunked", "legacy-chunk-table", "legacy-offsets" for older name arrays

[ObjectArray]
AutoDetect = true
InlineChunks = false      # chunk pointers stored in GObjects itself, with the count at +0x1000 (4.8 to 4.10)
PointerXorKey = 0x0

[MemberOffsets]
"UObject.ClassPrivate" = 0x10
"FProperty.Offset_Internal" = 0x4C

[Decryption]
Script = "Decryption/Game.lua"  # relative to the Configs folder

[Names]
Map = "Names/Game.toml"         # relative to the Configs folder: obfuscated names and their real names
```

`legacy-offsets` is a name table some 4.x games (State of Decay 2) use instead of `TNameEntryArray`: the names are packed in one block, and a name's index is its byte offset in that block. GNames is the global holding the block's address, with the block's size after it. The first names, which have small indices, are looked up in an array of offsets right before GNames, and `LegacyHardcodedNames` is how many entries it has. Auto-detection finds both, and where the string starts in an entry (`LegacyNameOffset`).

Member offsets (`UObject`, `UStruct`, `UFunction`, `UEnum`, `FField`, the property classes and so on) are computed for the version and match the Win64 shipping layouts of the engine sources from 4.0 to 6.0. With `Version = "Auto"`, the version is read from an engine version string in the game: a branch name (`++UE4+Release-4.27`, `++depot+UE4-Releases+4.10`, `++UE4+4.26-Mordhau`, `++unreal+4.22+UE4-Gunfire`), the full engine version (`4.13.2-0+UE4`, `5.8.3-58210709+++UE5+Release-5.8`, `5.7.4-++UE5+Release-5.7-CL-51494982`, `5.4.4-UE5-CL-0`, `6.0.0-61568780+++Fortnite+Release-44.10`), or on 5.3+ the crash session copy of it, which also covers custom branches (`5.7.4-1479628+pioneer_2.10.x`), and the member offsets are then found on the live objects, so games that changed the engine's layout dump without hand-written offsets. The version itself isn't needed and nothing falls back to it: whether properties are UObjects or FFields is read from the objects, the FName field order and flags from the names, and whether the game is Unreal Engine 4 or 5 from `FVector` (doubles mean 5). A member that can't be found is left unknown and reported, and a name pool or object array layout that can't be detected stops the setup with an error. `[MemberOffsets]` overrides single members and always wins; overridden members, and members the decryption script hooks, aren't searched for.

The search follows known objects and their relations. Names are compared without case, as the engine does, because a game can register one with a different spelling first (`GUID` for `Guid`):

| Members | Found from |
|---|---|
| `UObject.ClassPrivate`, `InternalIndex`, `NamePrivate`, `OuterPrivate`, `ObjectFlags` | The class pointer chain ending in the `Class` class, the object's own array index, names that resolve to identifiers, pointers to other objects, and a small bit mask most objects share |
| `UStruct.SuperStruct`, `Children`, `ChildProperties`, `PropertiesSize`, `MinAlignment`, `UField.Next` | `Class` → `Struct` → `Field` (or `Character` → `Pawn` → `Actor`), the first field a class owns, sibling functions linking to each other, `FColor`/`FGuid` sizes 4 and 0x10, an alignment that's a power of two dividing the size of most structs |
| `FField.ClassPrivate`, `NamePrivate`, `Next`, `FFieldClass.Name` | The first fields of `FGuid` and `FVector` (`A` → `B`, `X` → `Y`) and their `*Property` field classes |
| `UEnum.Names` | Enums whose name arrays start with a readable name |
| `UClass.ClassCastFlags`, `ClassDefaultObject` | `AActor`'s `CASTCLASS_AActor` next to `UClass`'s own cast flags (`UScriptStruct` and `UEnum` before 4.12); in games that shuffle the flag values, the offset where every class has the flags of its parent plus its own, and `AActor`/`UObject` pointing to `Default__Actor`/`Default__Object` |
| `UFunction.FunctionFlags`, `Func`, `ParmsSize` | `WasInputKeyJustReleased`'s flags and an exec function's, the code pointer every function carries, and the end of each function's last parameter |
| `Property.ElementSize`, `ArrayDim`, `Offset_Internal`, `PropertyFlags` | The `FGuid` and `FColor` members (size 4, one element, offsets 0, 1 and 8, their flags) |
| `ObjectPropertyBase.PropertyClass`, `StructProperty.Struct`, `ByteProperty.Enum`, `EnumProperty`, `BoolProperty`, `ArrayProperty.Inner` | `AController::PlayerState`/`Pawn`, `FTwoVectors`, `FCollisionResponseContainer`, `CreationMethod`/`AutoPossessAI`, a native bool of `UEngine`, `UGameViewportClient::DebugProperties` |
| `ClassProperty`/`SoftClassProperty.MetaClass`, `InterfaceProperty.InterfaceClass`, `MapProperty.KeyProp`/`ValueProp`, `SetProperty.ElementProp`, the delegate `SignatureFunction`s, `FieldPathProperty.PropertyClass` | The game's own properties of each class: the member is where most of them point to a class, a function, a property or a field class |

Only the members the dumper reads are listed and searched for. The values that differ from the version's layout go to `[FoundMemberOffsets]` (`[MeasuredMemberOffsets]` in older configs, which is still read) in the saved project, so generating from it later uses them, and the detection summary lists them. In the engine config dialog, *Find offsets* finds them too and lists each one. The ones that differ from the layout are highlighted, with the layout's value next to them, and *Save* stores those. Detection is skipped when the decryption script decrypts `UObject.ClassPrivate`, `NamePrivate` or `OuterPrivate`, since every search reads those.

## Finding GNames, GObjects, GWorld, ProcessEvent and DrawTransition
GNames and GObjects that the config leaves empty are searched for before the engine is set up, and GWorld once the objects can be read. The search reads the main module's code and data once and validates every candidate with the same detection that reads the layouts. In modular builds, where the engine is split into DLLs such as `Returnal-Core-Win64-Shipping.dll`, a global the main module doesn't hold is searched for in the engine module Unreal puts it in: GNames in `Core`, GObjects and ProcessEvent in `CoreUObject`, GWorld and DrawTransition in `Engine`, and WorldSignificanceManagers in `SignificanceManager`. What's found there is saved with that `Module`:

- **GNames**: every global the code references through a RIP-relative `lea`, `mov`, `cmp` and similar is tried as an `FNamePool`, as an older name array, and as a pointer to either. Candidates are ranked by how many pool blocks start with a valid entry, then by how often they're referenced. When GObjects is known, the pool that names its first object `CoreUObject` wins. When nothing is referenced directly, the globals used in the functions that reference strings like `ERROR_NAME_SIZE_EXCEEDED` or `FName::AppendString` are tried (functions come from `.pdata`, or a window around the reference on ELF), and last every pointer in writable data that leads to a `None` entry.
- **GObjects**: every slot in writable data, and every referenced global, that holds an array pointer and a sane count header is read as an object array. It needs a recognized item layout and either 16 of its first 32 objects with a vtable in one of the game's modules, or a first object that is the `CoreUObject` package. The engine also keeps hash maps full of objects, so the most convincing array in which each object's own index matches its position wins. When there is none, code that loads a global and decodes it with a constant XOR is followed: if that leads to such an array, its address and `PointerXorKey` are saved (Back 4 Blood does this). The key can be part of the instruction or a value in the game's memory. When GObjects is already set but can't be read with the saved `PointerXorKey`, the same code is searched for the key again, because a key in memory can change every time the game starts. The MDK and the internal SDK contain the key from the time of the dump, so such a game needs a `GObjects.Objects` hook there. A list without matching indices is only used as a last resort, and only if it also holds the objects' classes.
- **GWorld**: the one global in writable data that holds a loaded `World` (not its default object). When several do, the one used next to the `UEngine::GetWorldFromContextObject` message or `r.OneFrameThreadLag` is taken.
- **WorldSignificanceManagers**: `FSignificanceManagerModule::WorldSignificanceManagers`, the map from each world to its `USignificanceManager`. It leads to a live world without going through GWorld, which helps with games that encrypt GWorld. Candidates are the globals that code within 0x400 bytes of a reference to the `SignificanceManager` string reads or takes the address of, and they are read as maps. When that finds nothing, references to `/Script/SignificanceManager` are tried. Only the values are used: a map counts when every allocated element holds either no manager or a live object whose outer is a loaded `World`, with 0x18- or 0x20-byte elements, so games that hash the keys still match. The one with the most worlds wins. It is only found while a world has a significance manager.
- **ProcessEvent**: the function at the ProcessEvent vtable index of the first object, jump thunks followed. The index is the vtable entry whose code tests the `FUNC_Native` and `HasOutParms` flags. When no entry does, it's read from `ACharacter::execCanJump` (the native `Func` of `Character.CanJump`): that function and the calls it makes on the character, up to 10 deep, are searched for the virtual call on the character that passes parameters on the stack, which is ProcessEvent whether `CanJumpInternal` is a separate function or inlined.
- **DrawTransition**: `UGameViewportClient::DrawTransition` and its vtable index. The function that references the loading screen strings (`LoadingMessage`, `SavingMessage`, `ConnectingMessage` and so on; split-off `.pdata` fragments count toward their parent function) is looked for among `Default__GameViewportClient`'s vtable entries 0x40 to 0xBF, directly or through up to four calls or jumps, entries that reach it in fewer steps first. Known DrawTransition prologues are the fallback. The index goes to `[Engine] DrawTransitionIndex`.

These searches run on every engine setup that lacks the values, and what they find is kept like GNames and GObjects. `Ignore = true` in an offset's table turns its search off, for globals the game encrypts or that are never found. `SDK/Offsets.h` gets `ProcessEvent`, `DrawTransition`, `DrawTransitionIndex` and `WorldSignificanceManagers`, and the Dumpspace offsets `OFFSET_PROCESSEVENT`, `OFFSET_DRAWTRANSITION` and `INDEX_DRAWTRANSITION`. The MDK's `MDKRuntime::FindWorld` takes the outer of the first manager in `WorldSignificanceManagers` when GWorld isn't set or reads as null. For offsets with a `Module`, `SDK/Offsets.h` and the MDK's layout also name the module (`GObjectsModule` and so on, empty for the main module), and both runtimes add the RVA to that module's base. Dumpspace offsets have no module, so they keep the RVA and a warning is logged, and the IDA mappings leave such globals out.

Two members the engine doesn't reflect are found on the live objects and added to the dumped classes, so the SDK, the MDK and Dumpspace have them: `ULevel::Actors` (the first array between the `FURL` and `OwningWorld` that starts with an actor) and `AActor::OwnedComponents`. For that one, every candidate container between `RootComponent` and the component arrays has to hold the actor's root component and only components whose outer is the actor; up to 400 actors (or actor default objects in a menu) vote, and the element stride tells a `TArray` (8 bytes) from a `TSet` (16).

Encrypted globals aren't found this way. Set them in the config or find them with `Find` hooks in the decryption script. A GWorld or GEngine that the script decrypts is never searched for generically.

## Decryption
Games that encrypt pointers, indexes or names get a Lua script under `[Decryption] Script`. Every read the dumper makes goes through one override layer, so the script can replace any value before it is used. It fills the `Decrypt` table. Each hook gets the value as read and the address it was read from, and returns the decrypted value. A hook may ignore the value and compute the result itself, for example from wider encrypted data it reads through `Process`:

```lua
Decrypt["GObjects.Objects"] = function(value, address)
	return value ~ 0x8375
end

Decrypt["UObject.ClassPrivate"] = function(value, address)
	return (value ~ Process.ReadU64(Process.Base() + 0x5A1B2C0)) & 0x0000FFFFFFFFFFFF
end

Decrypt["FName.Entry"] = function(bytes, index)
	local decrypted = {}

	for position = 1, #bytes do
		decrypted[position] = string.char(bytes:byte(position) ~ 0x2A)
	end

	return table.concat(decrypted)
end
```

| Hook | Value |
|---|---|
| Any `[MemberOffsets]` name (`UObject.ClassPrivate`, `UObject.OuterPrivate`, `UStruct.SuperStruct`, `FField.Next`, `FProperty.Offset_Internal`, `FName.ComparisonIndex`, `FName.Number` and the rest) | The member as read, zero-extended to 64 bits; the result is cut back to the member's size. The address is the object plus the member offset |
| `UObject.NamePrivate`, `FField.NamePrivate`, `FFieldClass.Name` | The first 8 bytes of that object's FName as one value (`ComparisonIndex` in the low half, `Number` in the high half); returns them decrypted. Each owner can use its own scheme. The `FName.*` member hooks apply to every FName afterwards |
| `GObjects.Address`, `GNames.Address` | The resolved GObjects and GNames address, for globals that only hold an encrypted pointer to the real array or pool. Applied before layout detection |
| `GObjects.Objects` | The object list pointer (after `PointerXorKey`) |
| `GObjects.Chunk` | Each chunk pointer of a chunked object array; the address is where the chunk pointer is stored. Also applied while the object array layout is detected |
| `GObjects.Item` | The `UObject*` taken from an `FUObjectItem`; the address is the item's. Also applied while the object array layout is detected, for each item stride it tries |
| `GObjects.ItemAddress` | `function(itemAddress, index)`: where the `FUObjectItem` of that index is (0 when no chunk was found), for arrays with scrambled index math. When set, objects are read one by one instead of in bulk |
| `GObjects.NumElements`, `GObjects.MaxElements`, `GObjects.NumChunks`, `GObjects.MaxChunks` | The object array counts |
| `GNames.Block` | Name pool block pointers, and the chunk table and chunk pointers of the older name arrays |
| `GNames.Entry` | `FNameEntry*` pointers of the older name arrays |
| `GNames.EntryAddress` | `function(entryAddress, index)`: where the entry of that name index is (0 when no block was found), for pools that compute entry pointers differently. The header and name hooks still run on that entry |
| `GNames.Resolve` | `function(index)`: the whole name as a string, or nil to read it from the pool as usual |
| `FName.Header` | The 16-bit name pool entry header (wide flag and length) |
| `FName.Character` | `function(character, position, length, wide)`: one name character before UTF-16 decoding (a byte, or a 16-bit unit when `wide` is true), its position and the name's length in characters; returns the decrypted character. Runs before `FName.Entry`. Older name arrays pass the whole 1024-byte buffer |
| `FName.Entry` | `function(bytes, index)`: the raw name bytes before UTF-16 decoding (the whole 1024-byte buffer for the older name arrays, cut at the first zero afterwards) |
| `GWorld` | The world pointer read from GWorld |
| `GEngine` | The `UEngine` pointer read from GEngine. `MDKRuntime::FindEngine` and the live editor use it |
| `ULevel.Actors` | The data pointer of the level's actor array and the address of its header, for games that encrypt it in place. `ULevel.Actors_Num` and `ULevel.Actors_Max` hook its counts. The search for the array, the MDK's `Actors()` and the live editor use them |
| `USkinnedMeshComponent.ComponentSpaceTransformsArray_Address`, `USkeletalMesh.RefSkeleton_Address` | `function(object, address)`: where the bone array to read or the `FReferenceSkeleton` of that object is (0 when there is none; `address` is 0). The MDK gets `USkinnedMeshComponent::GetComponentSpaceTransforms()` with an `...Address()` variant, and `USkeletalMesh::GetRefSkeletonAddress()` from these hooks |
| `USceneComponent.RelativeLocation`, `USceneComponent.ComponentToWorld` | `function(value, address)`: one number of the `FVector` or `FTransform`, as its raw 8 bytes (4 when `FVector` uses floats), with that number's own address, so it is called 3 or 12 times per read (an `FTransform` includes two unused numbers). The MDK's `RelativeLocation()` uses it; `ComponentToWorld` isn't in the dump, so its hook only works together with the `_Address` hook below |
| `USceneComponent.RelativeLocation_Address`, `USceneComponent.ComponentToWorld_Address` | `function(component)`: where the value of that component is (0 when there is none), for games that moved it out of the component. The value hooks above still run on what is read there. The MDK gets `USceneComponent::GetRelativeLocation()` and `GetComponentToWorld()` from these hooks, each with an `...Address()` variant. |
| `APlayerState.GetPlayerName` | `function(character, position)`: one UTF-16 character of a player's name and its position, counted from 0; returns the decrypted character. The MDK gets `APlayerState::GetPlayerName()` from it, which reads `PlayerNamePrivate` (`PlayerName` in older engines) and returns UTF-8 |
| `<Class>.<Field>`, such as `AActor.RootComponent` or `APlayerState.PawnPrivate` | `function(value, address)`: any other reflected field of up to 8 bytes, or the data pointer of a `TArray` field, where `_Num` and `_Max` behind the name hook its counts. The dumper doesn't read these itself; the MDK's accessor for the field decrypts it, and the live editor shows the decrypted value (read-only). A dump warns when the field doesn't exist |

While a dump, a GObjects dump or a vtable dump is running, the game's memory is read as one snapshot: reads go through a cache of 256-byte lines, and member hooks (`UObject.*`, `FField.*` and the other struct members) and `FName.Character` are called once per distinct input. A member hook's result is reused for the same raw value at the same address, and a character's for the same character, position, length and `wide`, so these hooks should depend only on their arguments and on memory that doesn't change, such as key tables. The cache and the reused results are dropped when the dump finishes.

Games whose globals the generic search can't find (see [Finding GNames, GObjects, GWorld, ProcessEvent and DrawTransition](#finding-gnames-gobjects-gworld-processevent-and-drawtransition)) can find them in the script. `Find["GNames"]`, `Find["GObjects"]`, `Find["GWorld"]`, `Find["GEngine"]` and `Find["WorldSignificanceManagers"]` take no arguments and return the address to store as that offset (before the `.Address` hooks), or nil when nothing was found. `Find["ProcessEvent"]` and `Find["DrawTransition"]` return the address of the function; its index is then looked up in the vtable, and a function that isn't in it is reported as not found. When one is set, the generic search for that global is skipped. `Process.FindPattern(signature)` returns every match of an IDA-style signature in the main module's code, so a hook can check each match itself. `Process.FindPattern(signature, start, size)` only searches those bytes, such as the start of a function:

```lua
Find["GNames"] = function()
	for _, match in ipairs(Process.FindPattern("48 8D 0D ? ? ? ? E8 ? ? ? ? C6 05 ? ? ? ? 01")) do
		local pool = match + 7 + Process.ReadI32(match + 3)

		if Process.ReadU64(pool + 0x10) ~= 0 then
			return pool
		end
	end
end
```

Some games have their own function classes that keep a second code pointer besides `UFunction.Func`. The AngelScript functions of ARC Raiders and THE FINALS are `ASFunction_NoParams_JIT`, `ASFunction_ByteArg_JIT` and so on; their `Func` is empty and the compiled script code sits a little after it. `Exec["<class>"]` says where that pointer is, either as its offset in the function object or as a function that finds it:

```lua
Exec["ASFunction*"] = 0x180

Exec["ASFunction_*_JIT"] = function(object, funcOffset)
	return Process.ReadU64(object + funcOffset + 0x30)
end
```

The key is the name of the function object's class, and `*` stands for any text. An exact name wins over a pattern, and a longer pattern over a shorter one. The function gets the address of the function object and the offset of `UFunction.Func`, and returns the address of the code, or nil when that function has none. Addresses outside the main module are dropped. Keep helper code that only an `Exec` hook uses inside the hook: the MDK translates the rest of the script to C++ and stops at anything it can't translate.

`UFunction.Func` stays as it is. The second address is shown next to it: in the editor's function details, in the SDK and MDK comments (`// [0x0] [ASFunction_NoParams_JIT 0x1a2b3c4]`) and in the MCP tools. The IDA mappings name the code at both addresses. The Dumpspace files only have room for one address: `UFunction.Func`, or the second address when `Func` is empty. When several functions share the same code, its name ends in `_shared` and their number. The log says how many functions of each class were found.

Hooks run in their own Lua state with the `Process` functions, `Bits`, `Hex` and `Log`, and are called one at a time. Lua tables keep state between calls, such as per-object caches of decrypted headers. An unknown hook name stops the engine setup. A hook that fails or returns the wrong type is logged once and the raw value is used. Apart from the two address hooks, layout auto-detection reads raw values, so for games with encrypted names or objects turn `AutoDetect` off and set the layouts in the config. The plain SDK headers only describe the layout and don't decrypt.

### Decryption in the MDK and the internal SDK
When the config has a decryption script, generating the MDK or the internal SDK translates it to C++, into `Runtime/Decryption.hpp` (MDK) or `SDK/Decryption.h` (internal SDK, which reads memory directly). An MDK in [Rust, C# or Lua](Languages.md#encrypted-games) gets the script in that language. The translation fails the MDK with the line and the reason when the script uses something outside this subset:

- Integers are 64-bit with Lua's wrap-around, shift, comparison, `//` and `%` rules; booleans; strings. No floats, `/` or `^`.
- Tables hold any of these values and other tables, keyed by integers or strings: lists (`{1, 2}`, `{ {third, value}, {second} }`), keyed tables (`{ [0] = 5, [7] = 9 }`, `t[name] = v`) and tables with named fields (`{ steps = steps, rax = 0 }`, `t.rax`, `t.rax = v`). `t[k] = nil`, `t[k] == nil`, `#t`, `ipairs` and `pairs` work as in Lua, and every variable that holds a table shares its contents. A table with named fields has the fields of its constructor and the ones the script assigns through the variable that holds it.
- The kind of value in a table that starts empty, in a variable that starts as nil and in a function parameter is found from how the script uses it. A table that is only read holds strings when it is passed to `table.concat`, and integers otherwise.
- Strings with `#`, `..`, `==`, `byte` (one byte at a time), `sub`, `len`, `string.char`, `table.concat`, `tostring` and `Hex`, and `string.format` or `("..."):format(...)` with a literal format: `%d`, `%i`, `%u`, `%c`, `%o`, `%x`, `%X`, `%s`, `%q` and `%%` with flags, width and precision.
- `if`, `while`, numeric `for` with a constant step, `for k, v in ipairs(t)` and `pairs(t)`, `do`, `break`, `return` with several values, and `a and b or c` and `a or b` as values. Conditions are booleans, tables, table entries, or variables that can be nil (`local chunks = nil` ... `if chunks then`). A function that returns nil returns 0, an empty string, false or no table instead.
- Functions are defined at the top of the script, take and return any of these values, and can't call themselves. A table of functions at the top (`local cases = { [0] = function(packed) ... end, ... }`) becomes one function per entry, and `cases[key](packed)` calls the one for `key`. Hooks are assigned at the top as `Decrypt["Name"] = function(...)`. `Find` and `Exec` hooks are left out; only the dumper runs them.
- `Process.Base`, `Process.Read*` (integer reads, `ReadString` and `ReadWideString`), the `Bits` functions except `Pshufb`, `math.min` and `math.max`. `Log` and `print` calls are dropped.
- Top-level constants become `constexpr`; other top-level code runs once in `MDKDecryption::Initialize()`.

`GNames.Resolve` is translated too: the generated code asks it for each name first, and reads the name from the pool as usual when it returns nil. The members the MDK reads (`UObject.ClassPrivate`, FName members and any other hooked member) carry their decrypt function, so `Get` returns decrypted values.

The MDK also gets `Runtime/Runtime.hpp` (`MDKRuntime`), which reads GObjects and GNames through the same hooks: `Initialize`, `ObjectCount`, `ObjectAt`, `Objects`, `ResolveName`, `NameOf`, `PathName`, `FullName`, `ClassOf`, `OuterOf`, `IsA`, `FindObject(path)`, `FindObject<T>(path)`, `FindObjectsOfClass`, `FindEngine` and `FindWorld`. `FindEngine` uses GEngine when it is set, and otherwise returns the first live `Engine` object. `FindWorld` uses GWorld when it is set, and otherwise searches GObjects for a `World` whose `LevelCollections` holds levels, for games that encrypt GWorld. The MDK test program uses it when neither `--gworld` nor `--world` is given.

In the internal SDK, `UObject::ObjectCount`, `ObjectAt`, `FindObject`, `GetName`, `GetPathName`, `GetClass`, `GetOuter`, `IsA` and `FName::ToString` go through the hooks. The `UObject` fields themselves are the raw memory, so read the class, outer and name through those functions. Members whose configured offset lies outside the game's `UObject`, `UField` or `UStruct` size (offsets that only key a hook) are left out of the struct layouts.

`TMap` and `TSet` are `0x50` bytes, or `0x10` in games built with the engine's compact sets (`bUseCompactSetAsDefault`, for example Fortnite on 6.0). There is no setting for it: the size is found on the game's own map and set properties, and the SDK, the MDK and the live editor use the matching layout.

With `AutoDetect` on, the name and object array layouts are read from the game itself instead of being picked by engine version. The detection covers the layouts used from UE 4.0 to 6.0:

- **Name pool:** the FNamePool (blocks offset, entry header, length shift, stride, block bits). Without one, it falls back to the older name arrays: chunks stored inline (stock 4.0 to 4.22), a pointer to a chunk table or a flat array, with the name at any offset from +0x0C.
- **Object array:** a `TArray<UObject*>` (4.0 to 4.7), chunks stored inline (4.8 to 4.10), a flat array with the counts after the array pointer (4.11 to 4.19) or in front of it, and chunked arrays (4.20 and later, with the counts reordered in 5.8). Also detected: the `FUObjectItem` stride (8 for bare `UObject*` arrays, 16 in 4.11 and 4.12), where the `UObject*` sits, and packed items.

## Obfuscated names
Some games replace the names of properties, functions and parameters in the name pool with hashes; FragPunk turns `PlayerState` into `24516F6F1`. Class, struct and enum names stay readable. `[Names] Map` points to a TOML file of `"obfuscated" = "real"` pairs, and every name read from the name pool is replaced with its real name, so dumps, generated files, the live editor and member detection all see the real names. When the file is missing, for example after downloading a config from Dumpspace, a warning is logged and the names stay obfuscated.

`map-names` on the [command line](CommandLine.md) builds that file from an older dump of the same game that still has the real names, given as its Dumpspace files:

- **Members** are matched type by type in the order the game declares them, which stays the same even when the game shuffles field offsets, using their types and sizes. Members added or removed since the old dump are skipped over.
- **Functions** are matched in the order the engine registers them (by real name, last to first) using their signatures, and their parameters by position. UnLua's runtime copies (`__LuaFunction`) are left out of the matching and get the real name of the function they copy, with the suffix.
- **Votes:** each pairing is a vote. An obfuscated name stands for the same real name everywhere, so a name found in one type is used in all of them, and each round takes the names found so far as fixed points. A name is kept when one real name has the most votes, and each real name goes to one obfuscated name only.
- **What is mapped:** only names that aren't valid identifiers, which is what the hashes look like, so real names added or renamed since the old dump stay as they are.

Running it again with the map in place keeps the names it has and adds what they help find. Members and functions of types the old dump doesn't have are restored only where their names also appear in older types.
