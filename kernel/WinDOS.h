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
   最后一条 asm 只做 syscall。

   ★ clobber 只写"会被改、但编译器看不见结果"的寄存器。
     不要在 asm 里给 rax/rdi 赋值又把它们列进 clobber —— 编译器会认为
     那个值已经作废，后面的 mov 搬的就是垃圾（实测把 syscall 号打成了
     504550507，rsp 也变成 msg 指针）。赋值用 "=r" 输出才是对的。 */
/* 一条 asm 干完：先写号、再装参数、最后 syscall。
   模板里把 %0 放最后当输入操作数，并在 mov 前用 "movq %0,%%rax" ——
   实测把"号"和"参数"拆成两条 asm 时，参数会被分到 %rax 把号冲掉。 */
#define SYS0(n) \
    __asm__ volatile("movq $" n ", %%rax; syscall" ::: "rcx", "r11", "memory")
#define SYS1(n, a) \
    __asm__ volatile("movq %0, %%rdi; movq $" n ", %%rax; syscall" :: "r"((u64)(a)) : "rcx", "r11", "memory")
#define SYS2(n, a, b) \
    __asm__ volatile("movq %0, %%rdi; movq %1, %%rsi; movq $" n ", %%rax; syscall" \
                     :: "r"((u64)(a)), "r"((u64)(b)) : "rcx", "r11", "memory")
#define SYS_RET1(n, a, out) \
    __asm__ volatile("movq %1, %%rdi; movq $" n ", %%rax; syscall; movq %%rax, %0" \
                     : "=r"(out) : "r"((u64)(a)) : "rcx", "r11", "memory")
#define SYS_RET0(n, out) \
    __asm__ volatile("movq $" n ", %%rax; syscall; movq %%rax, %0" \
                     : "=r"(out) :: "rcx", "r11", "memory")
/* 6 参数版（窗口 API 用）：rdi/rsi/rdx/r10/r8/r9 */
#define SYS6(n, a, b, c, d, e, f) \
    __asm__ volatile("movq %0, %%rdi; movq %1, %%rsi; movq %2, %%rdx;" \
                     "movq %3, %%r10; movq %4, %%r8; movq %5, %%r9;" \
                     "movq $" n ", %%rax; syscall" \
                     :: "r"((u64)(a)), "r"((u64)(b)), "r"((u64)(c)), \
                        "r"((u64)(d)), "r"((u64)(e)), "r"((u64)(f)) \
                     : "rcx", "r11", "memory")

/* ── Win32-style syscall API (Ring3 user programs) ──
   syscall ABI: rax=num, rdi,rsi,rdx,r10,r8,r9 (rcx clobbered by CPU) */
static inline void WriteConsole(const char *s) { SYS1(SYS_S(SYS_WRITE_CONSOLE), s); }
/* ── 窗口按钮软限制（syscall 3/4/5）──
   注意：这是"界面层"的限制，不是安全边界 —— 管理员权限下
   TerminateProcess 依然可以结束进程。 */
static inline void DisableMaximize(void) { SYS0(SYS_S(SYS_DISABLE_MAXIMIZE)); }
static inline void DisableMinimize(void) { SYS0(SYS_S(SYS_DISABLE_MINIMIZE)); }
static inline void DisableClose(void)    { SYS0(SYS_S(SYS_DISABLE_CLOSE)); }
/* GetCurrentProcess()：syscall 7 —— 返回当前 pid */
static inline pid_t GetCurrentProcess(void) {
    u64 r; SYS_RET0(SYS_S(SYS_GET_CURRENT_PROCESS), r); return (pid_t)r;
}
/* TerminateProcess(pid, code)：syscall 6
     pid = 0 或自己 → 自终止；其它 pid → 从调度器移除；返回 -1 = 没有这个 pid */
static inline int TerminateProcess(pid_t pid, int code) {
    u64 r;
    __asm__ volatile("movq %1, %%rdi; movq %2, %%rsi; movq $" SYS_S(SYS_TERMINATE_PROCESS)
                     ", %%rax; syscall; movq %%rax, %0"
                     : "=r"(r) : "r"((u64)pid), "r"((u64)(int)code) : "rcx", "r11", "memory");
    return (int)r;
}
static inline void ExitProcess(int code) { TerminateProcess(GetCurrentProcess(), code); }

/* ── 系统信息 / 调试 / 输入（8–13）── */
static inline unsigned long long GetTickCount(void) {
    u64 r; SYS_RET0(SYS_S(SYS_GET_TICK_COUNT), r); return r;
}
static inline void Sleep(u32 ms)                   { SYS1(SYS_S(SYS_SLEEP), ms); }
static inline void GetDesktopResolution(u32 *w, u32 *h) { SYS2(SYS_S(SYS_GET_DESKTOP_RES), w, h); }
static inline void DebugPrint(const char *s)       { SYS1(SYS_S(SYS_DEBUG_PRINT), s); }
static inline void FatalError(const char *msg)     { SYS1(SYS_S(SYS_FATAL_ERROR), msg); }
static inline void GetMousePos(int *x, int *y)     { SYS2(SYS_S(SYS_GET_MOUSE_POS), x, y); }

/* ── 未实现：窗口 API（NaN 调用号，内核回 unimplemented）── */
static inline void DrawRect(int x, int y, int w, int h, u32 color) {
    SYS6(SYS_S(SYS_NA_DRAW_RECT), x, y, w, h, color, 0);
}
static inline int CreateWindow(int x, int y, int w, int h, const char *title) {
    u64 ret;
    __asm__ volatile("movq %1, %%rdi; movq %2, %%rsi; movq %3, %%rdx; movq %4, %%r10; movq %5, %%r8;"
                     "movq $" SYS_S(SYS_NA_CREATE_WINDOW) ", %%rax; syscall; movq %%rax, %0"
                     : "=r"(ret) : "r"((u64)x), "r"((u64)y), "r"((u64)w), "r"((u64)h), "r"((u64)title)
                     : "rcx", "r11", "memory");
    return (int)ret;
}
static inline void FillRect(int win, int x, int y, int w, int h, u32 color) {
    SYS6(SYS_S(SYS_NA_FILL_RECT), win, x, y, w, h, color);
}
static inline void DestroyWindow(int win) { SYS1(SYS_S(SYS_NA_DESTROY_WINDOW), win); }
/* PollInput: 光标由内核 isr2c 维护，用户程序不需要轮询；留着占位 */
static inline void PollInput(void)        { SYS0(SYS_S(SYS_NA_POLL_INPUT)); }
