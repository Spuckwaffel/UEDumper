# Example memory providers

Two working memory providers that serve UEDumper's [memory provider protocol](../../Docs/MemoryProvider.md) using the operating system's own calls (Toolhelp32 / `ReadProcessMemory` / `WriteProcessMemory` / `VirtualQueryEx` on Windows, `/proc` and `process_vm_readv` / `process_vm_writev` on Linux). Use them to see the protocol end to end, then replace the backend with your own driver, DMA card or hypervisor.

Both listen on `127.0.0.1:7878` by default, advertise the Modules, Regions and Write capabilities, and serve one client at a time.

## C++

Standalone CMake project, C++20, Windows and Linux. The OS-specific code lives in `BackendWindows.cpp` / `BackendLinux.cpp`. On Windows it also builds `MemhvProvider`, which shares everything but the backend (`BackendMemhv.cpp`) and shows what swapping one looks like.

```sh
cmake -S Cpp -B build
cmake --build build --config Release
./build/MemoryProvider                # 127.0.0.1:7878
./build/MemoryProvider 7979           # 127.0.0.1:7979
./build/MemoryProvider 0.0.0.0:7979   # or: MemoryProvider 0.0.0.0 7979
```

## DMA

`BackendMemProcFS.cpp` reads through [MemProcFS](https://github.com/ufrisk/MemProcFS) (`vmm.dll`), for example with an FPGA DMA card. It is Windows only and is built as `UEDumper-DMA-Provider` when `MEMPROCFS_DIR` names a folder with `vmmdll.h`, `leechcore.h` and `vmm.lib`, such as the `includes` folder of the MemProcFS repository:

```bat
cmake -S Cpp -B build -A x64 -DMEMPROCFS_DIR=C:/MemProcFS/includes
cmake --build build --config Release
```

Copy the executable next to `vmm.dll` to run it. Everything after `--` goes to MemProcFS, and the default is `-device fpga -memmap auto`. `--allow-write` after `--` turns writing on.

```bat
UEDumper-DMA-Provider.exe 7878 -- -device fpga://algo=1 -memmap auto
UEDumper-DMA-Provider.exe 7878 -- -device C:\Dumps\memory.dmp
```

Pages that aren't in the game PC's memory can't be read, and the thread count in the process list is always 0.

## Python

Single file, Python 3.10+, standard library only.

```sh
python3 Python/provider.py            # same arguments as the C++ provider
```

## Connecting UEDumper

```sh
UEDumper --memory-provider 127.0.0.1:7878 ...
```

In the desktop app, set it under Help → About & settings → Memory provider. On Linux, reading another process needs the same user and a permissive `ptrace_scope`, or root.
