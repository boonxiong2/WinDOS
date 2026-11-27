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

// Memory（内核函数，不是 syscall）
void *kmalloc(u32 size);
void kfree(void *ptr);
#define AllocMem kmalloc
#define FreeMem kfree
// Display / System / Debug / Input 见下方 syscall 段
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
   8  GetTickCount() → ms                已实现
   9  Sleep(ms)                          已实现（内核代 hlt）
   10 GetDesktopResolution(w*,h*)        已实现
   11 DebugPrint(s)                      已实现（串口/日志）
   12 FatalError(s)                      已实现（走内核 BSOD）
   13 GetMousePos(x*,y*)                 已实现
   2  （空闲——留给将来扩展）

   未实现的 API 不占编号：发 NaN 载荷（0xFFFFFFF1..0xFFFFFFF5，指数全 1 就是 NaN），
   内核按低 4 位认出是哪一个，回一句 "unimplemented: <名字>" 再返回 -1。
   （以前 CreateWindow 发 3、FillRect 发 4、DestroyWindow 发 5、PollInput 发 6，
     和软限制/Terminate 撞号，内核会把建窗当成"禁用最大化"、把轮询输入当成"终止进程"。）*/
#define SYS_WRITE_CONSOLE       1
#define SYS_DISABLE_MAXIMIZE    3
#define SYS_DISABLE_MINIMIZE    4
#define SYS_DISABLE_CLOSE       5
#define SYS_TERMINATE_PROCESS   6
#define SYS_GET_CURRENT_PROCESS 7
#define SYS_GET_TICK_COUNT      8
#define SYS_SLEEP               9
#define SYS_GET_DESKTOP_RES     10
#define SYS_DEBUG_PRINT         11
#define SYS_FATAL_ERROR         12
#define SYS_GET_MOUSE_POS       13
#define SYS_NA_DRAW_RECT        0xFFFFFFF1
#define SYS_NA_CREATE_WINDOW    0xFFFFFFF2
#define SYS_NA_FILL_RECT        0xFFFFFFF3
#define SYS_NA_DESTROY_WINDOW   0xFFFFFFF4
#define SYS_NA_POLL_INPUT       0xFFFFFFF5

/* 把编号塞进内联汇编的字符串里 */
#define SYS_S2(x) #x
#define SYS_S(x)  SYS_S2(x)

/* ── 参数装载铁律 ──
   不许把多个 "movq %N, %%reg" 写在同一条 asm 里：编译器可能把 %0 分给 %rsi、
   把 %1 分给 %rdi，两条 mov 就互相覆盖（实测打出一串乱码）。
   一个寄存器一条 asm，并把目标寄存器列进 clobber —— 编译器就不会再把它分给操作数。
   最后一条 asm 只做 syscall。 */
#define SYS_ARG(reg, val) \
    __asm__ volatile("movq %0, %%" reg :: "r"((u64)(val)) : reg, "memory")
#define SYS_CALL() \
    __asm__ volatile("syscall" ::: "rax", "rcx", "r11", "memory")
#define SYS_NUM(n) \
    __asm__ volatile("movq $" n ", %%rax" ::: "rax", "memory")

/* ── Win32-style syscall API (Ring3 user programs) ──
   syscall ABI: rax=num, rdi,rsi,rdx,r10,r8,r9 (rcx clobbered by CPU) */
static inline void WriteConsole(const char *s) {
    SYS_NUM(SYS_S(SYS_WRITE_CONSOLE));
    SYS_ARG("rdi", s);
    SYS_CALL();
}
/* ── 窗口按钮软限制（syscall 3/4/5）──
   注意：这是"界面层"的限制，不是安全边界 —— 管理员权限下
   TerminateProcess 依然可以结束进程。 */
static inline void DisableMaximize(void) {
    SYS_NUM(SYS_S(SYS_DISABLE_MAXIMIZE));
    SYS_CALL();
}
static inline void DisableMinimize(void) {
    SYS_NUM(SYS_S(SYS_DISABLE_MINIMIZE));
    SYS_CALL();
}
static inline void DisableClose(void) {
    SYS_NUM(SYS_S(SYS_DISABLE_CLOSE));
    SYS_CALL();
}
/* GetCurrentProcess()：syscall 7 —— 返回当前 pid
   （Ring3 程序拿自己的 pid；内核任务拿调度器的 pid；main = 0）*/
static inline pid_t GetCurrentProcess(void) {
    u64 r;
    SYS_NUM(SYS_S(SYS_GET_CURRENT_PROCESS));
    __asm__ volatile("syscall; movq %%rax, %0" : "=r"(r) :: "rax", "rcx", "r11", "memory");
    return (pid_t)r;
}
/* TerminateProcess(pid, code)：syscall 6
     pid = 0 或自己 → 自终止（切回内核，不再返回用户态）
     pid = 其它任务 → 从调度器移除该任务
     返回 -1 表示没有这个 pid
   code 目前被忽略（没有退出码存储）*/
static inline int TerminateProcess(pid_t pid, int code) {
    u64 r;
    SYS_NUM(SYS_S(SYS_TERMINATE_PROCESS));
    SYS_ARG("rdi", pid);
    SYS_ARG("rsi", (u64)(int)code);
    __asm__ volatile("syscall; movq %%rax, %0" : "=r"(r) :: "rax", "rcx", "r11", "memory");
    return (int)r;
}
static inline void ExitProcess(int code) { TerminateProcess(GetCurrentProcess(), code); }

/* ── 系统信息 / 调试 / 输入（8–13）── */
static inline unsigned long long GetTickCount(void) {
    u64 r;
    SYS_NUM(SYS_S(SYS_GET_TICK_COUNT));
    __asm__ volatile("syscall; movq %%rax, %0" : "=r"(r) :: "rax", "rcx", "r11", "memory");
    return r;
}
static inline void Sleep(u32 ms) {
    SYS_NUM(SYS_S(SYS_SLEEP));
    SYS_ARG("rdi", ms);
    SYS_CALL();
}
static inline void GetDesktopResolution(u32 *w, u32 *h) {
    SYS_NUM(SYS_S(SYS_GET_DESKTOP_RES));
    SYS_ARG("rdi", w);
    SYS_ARG("rsi", h);
    SYS_CALL();
}
static inline void DebugPrint(const char *s) {
    SYS_NUM(SYS_S(SYS_DEBUG_PRINT));
    SYS_ARG("rdi", s);
    SYS_CALL();
}
static inline void FatalError(const char *msg) {
    SYS_NUM(SYS_S(SYS_FATAL_ERROR));
    SYS_ARG("rdi", msg);
    SYS_CALL();
}
static inline void GetMousePos(int *x, int *y) {
    SYS_NUM(SYS_S(SYS_GET_MOUSE_POS));
    SYS_ARG("rdi", x);
    SYS_ARG("rsi", y);
    SYS_CALL();
}

/* ── 未实现：窗口 API（NaN 调用号，内核回 unimplemented）── */
static inline void DrawRect(int x, int y, int w, int h, u32 color) {
    SYS_NUM(SYS_S(SYS_NA_DRAW_RECT));
    SYS_ARG("rdi", x);
    SYS_ARG("rsi", y);
    SYS_ARG("rdx", w);
    SYS_ARG("r10", h);
    SYS_ARG("r8", color);
    SYS_CALL();
}
static inline int CreateWindow(int x, int y, int w, int h, const char *title) {
    u64 ret;
    SYS_NUM(SYS_S(SYS_NA_CREATE_WINDOW));
    SYS_ARG("rdi", x);
    SYS_ARG("rsi", y);
    SYS_ARG("rdx", w);
    SYS_ARG("r10", h);
    SYS_ARG("r8", title);
    __asm__ volatile("syscall; movq %%rax, %0" : "=r"(ret) :: "rax", "rcx", "r11", "memory");
    return (int)ret;
}
static inline void FillRect(int win, int x, int y, int w, int h, u32 color) {
    SYS_NUM(SYS_S(SYS_NA_FILL_RECT));
    SYS_ARG("rdi", win);
    SYS_ARG("rsi", x);
    SYS_ARG("rdx", y);
    SYS_ARG("r10", w);
    SYS_ARG("r8", h);
    SYS_ARG("r9", color);
    SYS_CALL();
}
static inline void DestroyWindow(int win) {
    SYS_NUM(SYS_S(SYS_NA_DESTROY_WINDOW));
    SYS_ARG("rdi", win);
    SYS_CALL();
}
/* PollInput: 光标由内核 isr2c 维护，用户程序不需要轮询；留着占位 */
static inline void PollInput(void) {
    SYS_NUM(SYS_S(SYS_NA_POLL_INPUT));
    SYS_CALL();
}
