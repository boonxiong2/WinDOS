# WinDOS

An x86_64 **UEFI hobby operating system** written from scratch: a Rust bootloader that loads a C++ kernel, running on QEMU + OVMF.

It descends from the *30-Day OS* (haribote) lineage, but everything here is a 64-bit rewrite. The old 32-bit BIOS/floppy version is archived at **[WinDOS-Legacy](https://github.com/boonxiong2/WinDOS-Legacy)**.

![screenshot](screenshot-1080p.png)

*1920×1080 · layered windows with soft shadows · login screen · taskbar clock (UEFI `GetTime` + PIT ticks) · software cursor*

> Most of the design notes in this repository are written in Chinese (`docs/内核避坑手册.md`). Code comments are mixed Chinese/English. This page is the English entry point.

## What actually works

Everything below was verified on QEMU, with the evidence noted.

| Area | Status / how to confirm |
|---|---|
| UEFI boot → kernel | The bootloader parses `KERNEL.BIN` out of an ExFAT `memdisk.img` — the kernel is **not** embedded in the PE image |
| Firmware handoff | `GetMemoryMap` → `ExitBootServices` with the real `ImageHandle` and `MapKey`, bounded retry, then `cli`; log line `EBS OK` |
| Device discovery | Asks UEFI where it booted from (`LoadedImage → DeviceHandle → DevicePath`) → controller kind / PCI address / partition LBA into `BootInfo`. No guessing, no hardcoded device numbers |
| Display | Sets its own mode, accepting **exactly 1920×1080** only — buffers are sized for FHD |
| Graphics | Layer/sheet system, soft shadows (composite subtract), window drag, close button, software cursor, taskbar clock |
| User mode | Login → `sysret` into **Ring 3** → `syscall` back to the kernel. `info registers` shows `CPL=3 / CS=002b / SS=0023` |
| Security model | `IOPL=0`, `UMIP` (CPUID-gated), syscall pointer validation bounded by `_bss_end`. ⚠️ **Known debt:** the user bit is set on kernel pages up to `_bss_end`, so Ring 3 can read kernel memory |
| Crash handling | Windows-11-style black screen with a **self-protecting** handler (re-entrancy guard + framebuffer pointer sanity check); `#DF` runs on a dedicated IST1 stack, so a triple fault still prints RIP/CR2 |
| Storage (ATA) | PIO **read + write** on a real disk; reads the FAT boot sector, writes and reads back a signature sector |
| Storage (NVMe) | Full stack: PCI enumeration → 64-bit BAR0 mapped into the page tables → `CAP=0x004008200F0107FF` → `CC=0x00460001` → `CSTS.RDY=1` → `IDENTIFY` → I/O queues → LBA read/write round-trip |
| Filesystem | ExFAT **read + write**: create, list, read back; multi-cluster files, same-name overwrite, delete; root directory cluster read from the BPB (`0x60`), bitmap written a whole cluster at a time |
| Filesystem × NVMe | ExFAT mounted **on top of NVMe** through a block-layer abstraction (NVMe preferred, ATA fallback) with a 4 KB bounce buffer |
| Memory | 64 MB **UEFI dynamic heap** (`AllocatePages` → `BootInfo` → page init); bitmap page allocator with self-test |
| Window management | One taskbar button per window · minimize (hide, object kept) · maximize (separate full-screen layer) · **dragging a maximized window restores it to the cursor** (Windows behaviour) |
| Logging | Dual write: serial + raw NVMe sectors |
| Scheduling | Cooperative round-robin in `desk/sched.h` (saves rbx/rbp/r12–r15 correctly). Self-test alternates two tasks 3 steps each; `sched_kill` stops a spinning task immediately. ⚠️ Not preemptive; Ring 3 programs are not yet scheduled as tasks |
| Drawing primitives | Clipped fill / blit / text in `sys/draw.h`, with a sentinel self-test (`[DRAW] selftest PASS` at boot) |

## Quick start

**Dependencies**

- `clang` / `lld` / `llvm-objcopy` (LLVM with the `x86_64-elf` target)
- **rustc 1.90.0** — the bootloader is built with `cargo build --target x86_64-unknown-uefi`. Newer point releases make the firmware crash; see the troubleshooting guide
- Python 3 — used by `tools/mkmemdisk.py` to generate the ExFAT image
- QEMU + OVMF: `OVMF.fd` is expected **next to the repository directory** (edit the path in `run.bat` if needed)

**Build**

```bat
build.bat
```

It compiles the C++ kernel → `llvm-objcopy` → `kernel/kernel.kern` → runs `tools/mkmemdisk.py` to produce `esp/memdisk.img` (ExFAT with `KERNEL.BIN` inside, 256 KB ceiling) → `cargo build` the bootloader → copies it to `esp/EFI/BOOT/BOOTX64.EFI`.

**Run**

```bat
run.bat
```

Or by hand:

```bat
qemu-system-x86_64 -m 512 -bios ..\OVMF.fd ^
  -drive file=fat:rw:esp,format=raw,if=none,id=esp ^
  -device ide-hd,drive=esp,bootindex=1
```

At the login prompt, type any user name and press Enter. The kernel enters Ring 3 and prints `HELLO FROM RING3` to COM1.

## Layout

```
src/main.rs          UEFI bootloader (Rust): locate disk / load kernel / EBS / pick mode → jump
kernel/kernel.cpp    kernel core: boot sequence, layered windows, login, Ring 3, syscall dispatch
kernel/sys/          gdt idt isr ps2 draw fill exception panic log
kernel/window/       layer (sheet) system + cursor definitions
kernel/fs/           exfat, ata (PIO read/write), nvme, memdisk
kernel/drivers/      io (port I/O — must be volatile), font (8×16 bitmap), mouse, serial, pid
kernel/desk/         page allocator, cooperative scheduler
kernel/security/     blue/death screen
kernel/user/         Ring 3 sample programs
tools/mkmemdisk.py   builds esp/memdisk.img (ExFAT + KERNEL.BIN)
docs/                troubleshooting handbook (Chinese), screenshots
IDEAS.md             roadmap + bug reports
```

## Not done yet (honest list)

- **USB / xHCI: completely absent.** No USB stick support, no hotplug, and on real hardware that means no USB keyboard or mouse
- **NVMe has no partitioning or formatting.** It reads and writes sectors and mounts an existing ExFAT volume, but will not create one; no PRP lists (single request ≤ 4 KB)
- **Kernel pages are readable from Ring 3** — the user bit is set up to `_bss_end` so the user stack stays accessible. The correct fix is to re-close kernel pages to supervisor-only
- No SMP / APIC / ACPI (single core, 8259 PIC), no FAT32 driver, no VFS, no real process abstraction
- Taskbar and clock are still drawn at 1× while the rest of the UI is scaled 2×
- Real-hardware porting list (Secure Boot signing, watchdog, pixel formats, USB HID, …) is in `docs/内核避坑手册.md §7`

## Documentation

- **`docs/内核避坑手册.md`** (Chinese) — the first thing to read when something breaks. Every entry is *symptom (what the log looks like) → root cause → which lines to change → how to verify*. Covers UEFI table offsets, the correct `ExitBootServices` sequence, clang `-O2` pitfalls, `volatile` port I/O, Ring 3 / GDT traps, the ATA PIO recipe, and the real-hardware checklist
- **`IDEAS.md`** — roadmap (`[+]` done / `[-]` partial / `[ ]` open) plus bug reports

## Lineage and credits

- The layer system and multitasking model come from **haribote / *30-Day OS* by Hidemi Kawai**. This project is a 64-bit rewrite of it
- The 32-bit BIOS + floppy version (Chinese font, file manager) is archived in **[WinDOS-Legacy](https://github.com/boonxiong2/WinDOS-Legacy)** with a bootable floppy image
- The name is a joke: `Win` as a nod to Windows, `DOS` as a jab at historical baggage. No affiliation with Microsoft
