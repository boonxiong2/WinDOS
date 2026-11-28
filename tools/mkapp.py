#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tools/mkapp.py — 把 kernel/user/*.cpp 编成独立 ELF/PE 程序，塞进 memdisk.img

为什么：内核现在支持从盘上加载 APP.BIN（ELF64 或 PE32+）。
        这样改用户程序不用重编内核。

用法：
  python tools/mkapp.py            # 只编 ELF
  python tools/mkapp.py --pe       # 额外编 PE32+（需要 lld-link + Windows 头）

输出：
  kernel/user/app.elf   （ELF64，PIE，静态）
  esp/memdisk.img 里追加 APP.BIN
"""
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLANG = r"C:\Program Files\LLVM\bin\clang++.exe"
LLD = r"C:\Program Files\LLVM\bin\ld.lld.exe"

SRC = os.path.join(ROOT, "kernel", "user", "hello.cpp")
OUT_ELF = os.path.join(ROOT, "kernel", "user", "app.elf")
INCLUDES = ["-I", os.path.join(ROOT, "kernel"),
            "-I", os.path.join(ROOT, "kernel", "boot"),
            "-I", os.path.join(ROOT, "kernel", "window"),
            "-I", os.path.join(ROOT, "kernel", "drivers")]

FLAGS = ["--target=x86_64-elf", "-ffreestanding", "-nostdlib", "-O2",
         "-mno-red-zone", "-fno-exceptions", "-fno-rtti",
         "-fno-stack-protector", "-fno-builtin", "-fPIC",
         "-mgeneral-regs-only", "-DSTANDALONE_APP"]   # 独立程序：自己定义 user_marker


def build_elf():
    obj = os.path.join(ROOT, "kernel", "user", "app.o")
    cmd = [CLANG] + FLAGS + INCLUDES + ["-c", SRC, "-o", obj]
    print("[mkapp]", " ".join(cmd[:6]), "...")
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print("[mkapp] compile FAILED\n" + r.stderr[:2000])
        return False
    # 链接：固定基址 0x400000，入口 user_main
    cmd = [LLD, "-Ttext=0x400000", "-e", "user_main", "-o", OUT_ELF, obj]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        print("[mkapp] link FAILED\n" + r.stderr[:2000])
        return False
    print(f"[mkapp] {OUT_ELF} {os.path.getsize(OUT_ELF)} B")
    return True


def main():
    if not build_elf():
        return 1
    print("[mkapp] 把 APP.BIN 加进 memdisk.img：用 tools/mkmemdisk.py --app 参数")
    return 0


if __name__ == "__main__":
    sys.exit(main())
