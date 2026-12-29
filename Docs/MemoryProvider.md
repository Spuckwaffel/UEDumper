# Memory providers

By default UEDumper reads and writes game memory with the operating system's own calls (`ReadProcessMemory` on Windows, `/proc/<pid>/mem` and `process_vm_readv` on Linux). A memory provider replaces those calls with your own code: a small server, written in any language, that UEDumper connects to over local TCP. Your server can use a kernel driver, a DMA card, a hypervisor, or anything else that can read memory.

The provider handles process listing, attaching, module and region lists, reads and writes. Everything else (detection, dumping, the live editor, Find a path) runs unchanged on top of it.

## Turning it on

- **Desktop app:** Help → About & settings → Memory provider, enter `host:port` (for example `127.0.0.1:7878`) and press Apply. It is saved in `UEDumper.toml` under `[Memory] Provider` and used from then on, including the process list. Leave it empty and press Apply to use the operating system again. A game that is already attached keeps the memory access it was attached with.
- **CLI:** add `--memory-provider 127.0.0.1:7878` to any command that attaches to a game.

UEDumper connects when it first needs the process list or attaches. If the connection drops, the next request reconnects and attaches to the same process ID again.

## Ready-made providers

The Releases page has two providers for Windows as separate downloads, each with its setup in `README.md`:

| Download | Reads through |
|---|---|
| `UEDumper-DMA-Provider` | A DMA card. This is our own provider, made for UEDumper. It uses the MemProcFS library to talk to the card, which you download separately. |
| `MemhvProvider` | The [memhv](https://github.com/SamuelTulach/memhv) hypervisor on AMD processors. Read-only and experimental. |

## Using a DMA card

`UEDumper-DMA-Provider` does this already. To write your own, run the provider on the machine that has the DMA card, next to UEDumper, and implement the requests with your DMA library (for example MemProcFS: `VMMDLL_PidList` for the process list, `VMMDLL_Map_GetModule` for modules, `VMMDLL_Map_GetVad` for regions, `VMMDLL_Scatter_*` for reads). The game runs on the other machine, and UEDumper never touches it directly.

- Reads arrive in batches (see [Read](#0x06-read)), which map directly onto scatter reads.
- UEDumper caches 4 KB pages for 100 ms, so most small reads never reach the provider. While it searches for offsets or dumps, it keeps the pages until it is done and reads the 64 KB block around a missing page.
- If writing is unsafe or unwanted, leave the Write capability off: the live editor then shows values but can't change them.
- If you can't get an image size, return `0` from Attach and UEDumper reads it from the PE header.

## Protocol

All integers are little-endian. A **string** is a `u16` byte length followed by that many UTF-8 bytes (no terminator).

Every request is:

| Field | Type | Meaning |
|---|---|---|
| length | `u32` | bytes that follow (opcode + body) |
| opcode | `u8` | the request, see below |
| body | … | depends on the opcode |

Every response is:

| Field | Type | Meaning |
|---|---|---|
| length | `u32` | bytes that follow (status + body) |
| status | `u8` | `0` = OK, otherwise an error code |
| body | … | depends on the opcode; empty when status isn't `0` |

UEDumper sends one request at a time on a connection and waits for its response.

### Status codes

| Code | Meaning |
|---|---|
| 0 | OK |
| 1 | Not found (process or address) |
| 2 | Access denied |
| 3 | No main module |
| 4 | Not supported |
| 5 | Failed (any other error) |

### 0x01 Hello

Sent once after connecting.

Request body: `u32 version` (currently `1`).

Response body:

| Field | Type | Meaning |
|---|---|---|
| version | `u32` | the protocol version the provider speaks (`1`) |
| capabilities | `u32` | bit 0: Modules, bit 1: Regions, bit 2: Write, bit 3: Find offsets |

Process listing, Attach and Read are required. For a missing capability UEDumper falls back as follows:

- **No Modules:** the module list holds only the main module.
- **No Regions:** the data scan for GObjects and GNames covers only the main module.
- **No Write:** live editor edits fail.
- **No Find offsets:** UEDumper searches for the offsets itself.

### 0x02 List processes

Request body: empty.

Response body: `u32 count`, then per process:

| Field | Type |
|---|---|
| process ID | `u32` |
| thread count | `u32` |
| name | string (executable file name, e.g. `Game-Win64-Shipping.exe`) |

UEDumper also uses this list to find a process by name (case-insensitive).

### 0x03 Attach

Request body: `u32 processId`.

Response body:

| Field | Type | Meaning |
|---|---|---|
| process name | string | executable file name |
| module name | string | main module file name |
| module path | string | main module full path (may be empty) |
| base address | `u64` | main module base |
| size | `u64` | main module size, or `0` to let UEDumper read it from the image header |

Errors: `1` (not running), `2` (access denied), `3` (no main module). Later requests on this connection refer to this process.

### 0x04 Modules

Request body: empty.

Response body: `u32 count`, then per module: `string name`, `string path`, `u64 base`, `u64 size`.

### 0x05 Regions

Request body: empty.

Response body: `u32 count`, then per region:

| Field | Type | Meaning |
|---|---|---|
| base | `u64` | region start |
| size | `u64` | region size |
| protection | string | three characters `r`/`w`/`x` or `-`, e.g. `rw-`, `r-x` |
| path | string | backing file, or empty |

UEDumper scans readable, non-executable regions for GObjects and GNames.

### 0x06 Read

Request body: `u32 count`, then per entry: `u64 address`, `u32 size`. A single read is a batch of one.

Response body, per entry in the same order:

| Field | Type | Meaning |
|---|---|---|
| ok | `u8` | `1` if the whole entry was read, `0` if not |
| data | `size` bytes | only present when `ok` is `1` |

The response status is `0` even when some entries fail. Failures are reported per entry. Entries are at most 16 MB each.

### 0x07 Write

Request body: `u64 address`, `u32 size`, then `size` bytes.

Response body: empty. Status `0` when every byte was written, otherwise an error code.

### 0x08 Find offsets

Lets the provider search for the engine's offsets where the game runs, which is much faster than reading the game's module over a slow connection. UEDumper still detects the layouts and member offsets itself. It searches on its own when the request fails, when GNames or GObjects is missing from the response, or when the game uses a decryption script.

Request body: empty.

Response body:

| Field | Type | Meaning |
|---|---|---|
| engine version | string | e.g. `4.27`, or empty if it isn't known |
| found count | `u32` | followed by that many found offsets |
| failure count | `u32` | followed by that many strings, `<name>: <reason>` |

Per found offset:

| Field | Type | Meaning |
|---|---|---|
| name | string | `GNames`, `GObjects`, `ProcessEvent`, `GWorld`, `GEngine`, `DrawTransition` or `WorldSignificanceManagers`; others are ignored |
| module | string | the module it is in, or empty for the main module |
| RVA | `u64` | offset from the module's base |
| vtable index | `i32` | for `ProcessEvent` and `DrawTransition`, otherwise `-1` |
| method | string | how it was found, shown to the user |

## Android games

For a game on a phone, the provider has to run on the phone, for example as a library inside the game. Forward its port to your computer with `adb forward tcp:7878 tcp:7878` and use `127.0.0.1:7878` as the provider.

Games in an Android container on a Linux PC, such as Waydroid, need no provider: run UEDumper as root and attach to the game's process. It uses `libUE4.so` or `libUnreal.so` as the main module and reads ARM64 games as ARM64, even though the container translates them to x86.

## Example providers

`Examples/MemoryProvider` has two working providers that use the operating system's own calls, so you can see the protocol end to end before you swap in your own backend:

- `Cpp/`: a C++ provider for Windows and Linux (CMake).
- `Python/provider.py`: a single-file Python provider for Windows and Linux.

Start one, then point UEDumper at it with `--memory-provider 127.0.0.1:7878`.
