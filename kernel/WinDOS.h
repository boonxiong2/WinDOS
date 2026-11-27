/* WinDOS.h — kernel API */
#pragma once
#include "boot/types.h"

/* Colors: write 0xRRGGBB values (B low byte → framebuffer BGR byte0) */
const u32 black = 0x00000000;
const u32 white = 0x00FFFFFF;
const u32 red = 0x00FF0000;
const u32 green = 0x0000FF00;
const u32 blue = 0x000000FF;
const u32 yellow = 0x00FFFF00;
const u32 trans = 0x00FF00FF;
typedef u32 pid_t;

// Process —— 实现见下方 syscall 内联（6=TerminateProcess / 7=GetCurrentProcess）

// Display
void GetDesktopResolution(u32 *w, u32 *h);
// Memory
void *kmalloc(u32 size);
void kfree(void *ptr);
#define AllocMem kmalloc
#define FreeMem kfree
// System
u64 GetTickCount();
void Sleep(u32 ms);
// Debug
void DebugPrint(const char *s);
void FatalError(const char *msg);
// Time (add later)
/*
 * u128 GetCurrentTime();
 *...
 */
// Sheet (Add later)
/*
 * void PauseAutoRefresh();
 * ...
 */
/*Window
 *Fullscreen((layer)win);
 *...
 */
/* ── syscall 编号表（唯一来源）──
   内核 syscall_dispatch() 里的 if 分支必须和这张表一一对应，不许各写一套。

   1  WriteConsole(ptr)                  已实现
   3  DisableMaximize                    已实现
   4  DisableMinimize                    已实现
   5  DisableClose                       已实现
   6  TerminateProcess(pid, code)        已实现
   7  GetCurrentProcess()                已实现
   2  （空闲——留给将来扩展）

   未实现的 API 不占编号：发 NaN 载荷（0xFFFFFFF1..0xFFFFFFF5，指数全 1 就是 NaN），
   内核按低 4 位认出是哪一个，回一句 "unimplemented: <名字>" 再返回 -1。
   （不用另借寄存器带标签——FillRect 六个参数正好把 r9 占满，标签会被冲掉。）
   这样以后加多少 API 都不会再撞号——以前 CreateWindow 发 3、FillRect 发 4、
   DestroyWindow 发 5、PollInput 发 6，和软限制/Terminate 撞了号，
   内核会把建窗当成"禁用最大化"、把轮询输入当成"终止进程"，不报错纯静默错乱。*/ 
#define SYS_WRITE_CONSOLE       1
#define SYS_NA_UNIMPL           0xFFFFFFF1   /* NaN 载荷：不是合法调用号 */
#define SYS_NA_DRAW_RECT        0xFFFFFFF1
#define SYS_NA_CREATE_WINDOW    0xFFFFFFF2
#define SYS_NA_FILL_RECT        0xFFFFFFF3
#define SYS_NA_DESTROY_WINDOW   0xFFFFFFF4
#define SYS_NA_POLL_INPUT       0xFFFFFFF5
#define SYS_DISABLE_MAXIMIZE    3
#define SYS_DISABLE_MINIMIZE    4
#define SYS_DISABLE_CLOSE       5
#define SYS_TERMINATE_PROCESS   6
#define SYS_GET_CURRENT_PROCESS 7

/* 把编号塞进内联汇编的字符串里 */
#define SYS_S2(x) #x
#define SYS_S(x)  SYS_S2(x)

/* ── Win32-style syscall API (Ring3 user programs) ──
   syscall ABI: rax=num, rdi,rsi,rdx,r10,r8,r9 (rcx clobbered by CPU) */
static inline void WriteConsole(const char *s) {
    __asm__ volatile(
        "movq $" SYS_S(SYS_WRITE_CONSOLE) ", %%rax; movq %0, %%rdi; syscall"
        :: "r"((u64)s) : "rax", "rdi", "rcx", "r11", "memory");
}
/* ── 窗口按钮软限制（syscall 3/4/5）──
   注意：这是"界面层"的限制，不是安全边界 —— 管理员权限下
   TerminateProcess 依然可以结束进程。 */
static inline void DisableMaximize(void) {
    __asm__ volatile("movq $" SYS_S(SYS_DISABLE_MAXIMIZE) ", %%rax; syscall" ::: "rax", "rcx", "r11", "memory");
}
static inline void DisableMinimize(void) {
    __asm__ volatile("movq $" SYS_S(SYS_DISABLE_MINIMIZE) ", %%rax; syscall" ::: "rax", "rcx", "r11", "memory");
}
static inline void DisableClose(void) {
    __asm__ volatile("movq $" SYS_S(SYS_DISABLE_CLOSE) ", %%rax; syscall" ::: "rax", "rcx", "r11", "memory");
}
/* GetCurrentProcess()：syscall 7 —— 返回当前 pid
   （Ring3 程序拿自己的 pid；内核任务拿调度器的 pid；main = 0）*/
static inline pid_t GetCurrentProcess(void) {
    u64 r;
    __asm__ volatile("movq $" SYS_S(SYS_GET_CURRENT_PROCESS) ", %%rax; syscall; movq %%rax, %0"
                     : "=r"(r) :: "rcx", "r11", "memory");
    return (pid_t)r;
}
/* TerminateProcess(pid, code)：syscall 6
     pid = 0 或自己 → 自终止（切回内核，不再返回用户态）
     pid = 其它任务 → 从调度器移除该任务
     返回 -1 表示没有这个 pid
   code 目前被忽略（没有退出码存储）*/
static inline int TerminateProcess(pid_t pid, int code) {
    u64 r;
    __asm__ volatile("movq $" SYS_S(SYS_TERMINATE_PROCESS) ", %%rax; movq %1, %%rdi; movq %2, %%rsi; syscall; movq %%rax, %0"
                     : "=r"(r) : "r"((u64)pid), "r"((u64)(int)code)
                     : "rax", "rdi", "rsi", "rcx", "r11", "memory");
    return (int)r;
}
static inline void ExitProcess(int code) { TerminateProcess(GetCurrentProcess(), code); }

static inline void DrawRect(int x, int y, int w, int h, u32 color) {
    __asm__ volatile(
        "movq $" SYS_S(SYS_NA_DRAW_RECT) ", %%rax;"
        "movq %0, %%rdi; movq %1, %%rsi; movq %2, %%rdx;"
        "movq %3, %%r10; movq %4, %%r8; syscall"
        :: "r"((u64)x), "r"((u64)y), "r"((u64)w), "r"((u64)h), "r"((u64)color)
        : "rax", "rdi", "rsi", "rdx", "r10", "r8", "rcx", "r11", "memory");
}
static inline int CreateWindow(int x, int y, int w, int h, const char *title) {
    u64 ret;
    __asm__ volatile(
        "movq $" SYS_S(SYS_NA_CREATE_WINDOW) ", %%rax;"
        "movq %1, %%rdi; movq %2, %%rsi; movq %3, %%rdx;"
        "movq %4, %%r10; movq %5, %%r8; syscall; movq %%rax, %0"
        : "=r"(ret)
        : "r"((u64)x), "r"((u64)y), "r"((u64)w), "r"((u64)h), "r"((u64)title)
        : "rax", "rdi", "rsi", "rdx", "r10", "r8", "rcx", "r11", "memory");
    return (int)ret;
}
static inline void FillRect(int win, int x, int y, int w, int h, u32 color) {
    u64 w0 = win, x0 = x, y0 = y, w1 = w, h1 = h, c0 = color;
    __asm__ volatile(
        "movq $" SYS_S(SYS_NA_FILL_RECT) ", %%rax;"
        "movq %0, %%rdi; movq %1, %%rsi; movq %2, %%rdx;"
        "movq %3, %%r10; movq %4, %%r8; movq %5, %%r9; syscall"
        :: "m"(w0), "m"(x0), "m"(y0), "m"(w1), "m"(h1), "m"(c0)
        : "rax", "rdi", "rsi", "rdx", "r10", "r8", "r9", "rcx", "r11", "memory");
}
static inline void DestroyWindow(int win) {
    __asm__ volatile(
        "movq $" SYS_S(SYS_NA_DESTROY_WINDOW) ", %%rax; movq %0, %%rdi; syscall"
        :: "r"((u64)win) : "rax", "rdi", "rcx", "r11", "memory");
}

/* SYS_POLL_INPUT(12): process pending mouse packets (keeps cursor alive in user loop) */
static inline void PollInput(void) {
    __asm__ volatile(
        "movq $" SYS_S(SYS_NA_POLL_INPUT) ", %%rax; syscall"
        :: : "rax", "rcx", "r11", "memory");
}
