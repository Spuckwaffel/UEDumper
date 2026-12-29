# DMA provider

`UEDumper-DMA-Provider.exe` is a custom memory provider made for UEDumper. It lets UEDumper read a game through a DMA card. It isn't MemProcFS itself: it answers UEDumper's requests and uses the MemProcFS library to talk to the card.

Run it on Windows, on the PC that has the card.

## Setup

1. Download [MemProcFS](https://github.com/ufrisk/MemProcFS/releases) for Windows and extract it. Check that it works with your card on its own first.
2. Copy `UEDumper-DMA-Provider.exe` into that folder, next to `vmm.dll`.
3. Install the [Visual C++ Redistributable](https://aka.ms/vs/17/release/vc_redist.x64.exe) if Windows says that `MSVCP140.dll` or `VCRUNTIME140.dll` is missing.
4. Start the provider and leave it open. Starting can take a while.

```bat
UEDumper-DMA-Provider.exe
```

5. In UEDumper, open **Help > About & settings > Memory provider**, enter `127.0.0.1:7878` and press **Apply**. With `UEDumperCLI`, add `--memory-provider 127.0.0.1:7878`.

## Options

```bat
UEDumper-DMA-Provider.exe 7979
UEDumper-DMA-Provider.exe 7878 -- --allow-write
UEDumper-DMA-Provider.exe 7878 -- -device fpga -printf -v
```

- The first argument is the port, or `host:port`.
- Options for the provider and MemProcFS go after `--`. Without a MemProcFS option it uses `-device fpga`. When you add one, write `-device` yourself too.
- It only reads by default. `--allow-write` lets the live editor change values.
- `-printf -v` shows why MemProcFS can't open the card.

The provider has no password. Keep it on `127.0.0.1`, so other computers can't read memory through it.

## About this file

`UEDumper-DMA-Provider.exe` was built for UEDumper and is included ready to use. The source of a newer version is in `Examples/MemoryProvider/Cpp` of the UEDumper repository, in `BackendMemProcFS.cpp`. The MemProcFS library isn't included.

SHA-256: `63236e0ee43368a53d7ff8a271b9ca5c95dfc583df7c28d23c0c602168b5464e`
