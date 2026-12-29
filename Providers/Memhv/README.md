# memhv provider

Lets UEDumper read a game through [memhv](https://github.com/SamuelTulach/memhv), an open source hypervisor for Windows by Samuel Tulach. It runs on the same PC as the game.

**This is experimental.** It has only been checked against a simulated memhv, not the real driver. A hypervisor runs below Windows, so a fault in it can crash or freeze the PC. Save your work first.

## You need

- Windows 10 or 11, 64-bit
- An AMD processor with SVM turned on in the BIOS
- Hyper-V turned off
- The memhv driver, built and loaded by you. It isn't included; see [its page](https://github.com/SamuelTulach/memhv)

## Setup

1. Load memhv.
2. Start the provider and leave it open:

```bat
MemhvProvider.exe
```

3. In UEDumper, open **Help > About & settings > Memory provider**, enter `127.0.0.1:7878` and press **Apply**. With `UEDumperCLI`, add `--memory-provider 127.0.0.1:7878`.

For another port, use `MemhvProvider.exe 7979`. The provider has no password. Keep it on `127.0.0.1`, so other computers can't read memory through it.

## Limits

- It only reads. The live editor shows values but can't change them.
- Memory that Windows moved to the page file can't be read. If part of a dump is missing, play for a moment so the game loads it again, then retry.
- When Windows denies the list of memory regions, UEDumper searches for GNames and GObjects in the game's main module only.
- memhv keeps a reference to every process it reads, so a closed game can stay in the process list until you restart Windows.

| Message | Meaning |
|---|---|
| `memhv isn't running` | The driver isn't loaded, or the processor isn't supported |
| `cannot listen on 127.0.0.1:7878` | Another program uses that port, often a second provider |

The source is in `Examples/MemoryProvider/Cpp` of the UEDumper repository.
