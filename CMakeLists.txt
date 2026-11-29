# CMakeLists.txt — 只给 CLion 做项目索引用的，**真正的构建走 build.bat**
#
# 为什么要它：CLion 用 CMake 项目模型来解析代码；给了正确的 include 路径和
# freestanding 编译参数，clangd 才不会把内核代码当普通 C++ 乱报错。
# 在这里 build 会失败（缺链接脚本/引导器），这是预期的——用 build.bat 构建。

cmake_minimum_required(VERSION 3.20)

# CLion 默认工具链是 MinGW g++，它不认 --target=x86_64-elf。
# 必须在 project() 之前钉死编译器，否则编译器信息收集阶段就报错。
set(CMAKE_CXX_COMPILER "C:/Program Files/LLVM/bin/clang++.exe" CACHE FILEPATH "" FORCE)
set(CMAKE_C_COMPILER   "C:/Program Files/LLVM/bin/clang.exe"   CACHE FILEPATH "" FORCE)

project(WinDOS LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 所有内核源码（不含 Rust 引导器）
add_executable(WinDOS
        kernel/kernel.cpp
        kernel/user/hello.cpp
        kernel/fs/exfat.cpp
        kernel/fs/memdisk.cpp
)

target_include_directories(WinDOS PRIVATE
        kernel
        kernel/boot
        kernel/drivers
        kernel/window
        kernel/sys
        kernel/fs
        kernel/desk
        kernel/security
)

# 和 build.bat 一致的 freestanding 参数：clangd 靠这个正确解析
target_compile_options(WinDOS PRIVATE
        --target=x86_64-elf
        -ffreestanding
        -nostdlib
        -mno-red-zone
        -fno-exceptions
        -fno-rtti
        -fno-builtin
        -fno-stack-protector
        -mgeneral-regs-only
        -Wno-writable-strings
)
