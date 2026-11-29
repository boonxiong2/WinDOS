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
   2  ExitProcess(code)                  已实现（结束当前进程）
   3  DisableMaximize(hWnd)              已实现（只能改自己的窗口）
   4  DisableMinimize(hWnd)              已实现
   5  DisableClose(hWnd)                 已实现
   6  TerminateProcess(pid, code)        已实现
   7  GetCurrentProcess()                已实现（进程句柄）
   18 GetCurrentProcessID()              已实现（进程 ID）
   8  GetTickCount() → ms                已实现
   9  Sleep(ms)                          已实现（内核代 hlt）
   10 GetDesktopResolution(w*,h*)        已实现
   11 DebugPrint(s)                      已实现（串口/日志）
   12 FatalError(s)                      已实现（走内核 BSOD）
   13 GetMousePos(x*,y*)                 已实现
   14 CreateWindow(x,y,w,h,title)        已实现 → 返回句柄
   15 DestroyWindow(h)                   已实现（只能销毁自己的）
   16 RenameWindow(h,name)               已实现（只能改自己的）
   17 GetActiveWindow()                  已实现（最近激活的窗口句柄，没有则 -1）
   17 GetCurrentWindow()                 已实现（当前进程的窗口句柄，没有则 -1）

   未实现的 API 统一发 0xFFFFFFFF（NaN），内核直接返回 -1，不区分是哪一个。
   （以前 CreateWindow 发 3、FillRect 发 4、DestroyWindow 发 5、PollInput 发 6，
     和软限制/Terminate 撞号，内核会把建窗当成"禁用最大化"、把轮询输入当成"终止进程"。）*/
#define SYS_WRITE_CONSOLE       1
#define SYS_EXIT                2      /* ExitProcess(code)：结束当前进程 */
#define SYS_DISABLE_MAXIMIZE    3
#define SYS_DISABLE_MINIMIZE    4
#define SYS_DISABLE_CLOSE       5
#define SYS_TERMINATE_PROCESS   6
#define SYS_GET_CURRENT_PROCESS 7     /* → 进程句柄 */
#define SYS_GET_CURRENT_PROC_ID 18    /* → 进程 ID   */
#define SYS_GET_TICK_COUNT      8
#define SYS_SLEEP               9
#define SYS_GET_DESKTOP_RES     10
#define SYS_DEBUG_PRINT         11
#define SYS_FATAL_ERROR         12
#define SYS_GET_MOUSE_POS       13
#define SYS_CREATE_WINDOW       14
#define SYS_DESTROY_WINDOW      15
#define SYS_RENAME_WINDOW       16
#define SYS_GET_ACTIVE_WINDOW   17
#define SYS_GET_CURRENT_WINDOW  17
#define SYS_NA_UNIMPL          0xFFFFFFFF   /* 未实现 API 统一调用号 = NaN */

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
/* ★ 参数约束必须用 "m"（内存操作数），不能用 "r"：
     用 "r" 时编译器可能把参数就分配到 %rdi/%rsi/%rdx，
     而模板里又 "movq %N, %%rdi" → 两条指令互相覆盖，参数全错。
     （实测 CreateWindow 的 x/y/w/h 全乱，一个窗口都没建出来。）*/
#define SYS0(n) \
    __asm__ volatile("movq $" n ", %%rax; syscall" \
                     ::: "rax", "rcx", "r11", "memory")
#define SYS1(n, a) do { u64 _v0 = (u64)(a); \
    __asm__ volatile("movq %0, %%rdi; movq $" n ", %%rax; syscall" \
                     :: "m"(_v0) : "rax", "rdi", "rcx", "r11", "memory"); } while (0)
#define SYS2(n, a, b) do { u64 _v0 = (u64)(a), _v1 = (u64)(b); \
    __asm__ volatile("movq %0, %%rdi; movq %1, %%rsi; movq $" n ", %%rax; syscall" \
                     :: "m"(_v0), "m"(_v1) : "rax", "rdi", "rsi", "rcx", "r11", "memory"); } while (0)
#define SYS_RET1(n, a, out) do { u64 _v0 = (u64)(a); \
    __asm__ volatile("movq %1, %%rdi; movq $" n ", %%rax; syscall; movq %%rax, %0" \
                     : "=r"(out) : "m"(_v0) : "rax", "rdi", "rcx", "r11", "memory"); } while (0)
#define SYS_RET0(n, out) \
    __asm__ volatile("movq $" n ", %%rax; syscall; movq %%rax, %0" \
                     : "=r"(out) :: "rax", "rcx", "r11", "memory")
/* 6 参数版（窗口 API 用）：rdi/rsi/rdx/r10/r8/r9 */
#define SYS6(n, a, b, c, d, e, f) do { \
    u64 _v0 = (u64)(a), _v1 = (u64)(b), _v2 = (u64)(c); \
    u64 _v3 = (u64)(d), _v4 = (u64)(e), _v5 = (u64)(f); \
    __asm__ volatile("movq %0, %%rdi; movq %1, %%rsi; movq %2, %%rdx;" \
                     "movq %3, %%r10; movq %4, %%r8; movq %5, %%r9;" \
                     "movq $" n ", %%rax; syscall" \
                     :: "m"(_v0), "m"(_v1), "m"(_v2), "m"(_v3), "m"(_v4), "m"(_v5) \
                     : "rax", "rdi", "rsi", "rdx", "r10", "r8", "r9", "rcx", "r11", "memory"); } while (0)

/* ── Win32-style syscall API (Ring3 user programs) ──
   syscall ABI: rax=num, rdi,rsi,rdx,r10,r8,r9 (rcx clobbered by CPU) */
static inline void WriteConsole(const char *s) { SYS1(SYS_S(SYS_WRITE_CONSOLE), s); }
/* ── 窗口按钮软限制（syscall 3/4/5）──
   注意：这是"界面层"的限制，不是安全边界 —— 管理员权限下
   TerminateProcess 依然可以结束进程。 */
/* 参数是窗口句柄（只能用自己进程的窗口）*/
static inline int DisableMaximize(int hWnd) { u64 r; SYS_RET1(SYS_S(SYS_DISABLE_MAXIMIZE), hWnd, r); return (int)r; }
static inline int DisableMinimize(int hWnd) { u64 r; SYS_RET1(SYS_S(SYS_DISABLE_MINIMIZE), hWnd, r); return (int)r; }
static inline int DisableClose(int hWnd)    { u64 r; SYS_RET1(SYS_S(SYS_DISABLE_CLOSE),    hWnd, r); return (int)r; }
/* ── 进程句柄 vs 进程 ID（Win32 语义）──
   GetCurrentProcess()   → 进程**句柄**（句柄表下标），给 TerminateProcess 这类 API 用
   GetCurrentProcessID() → 进程 **ID**（PID，4 字节编号）
   句柄可复用、PID 不复用——两个不同的命名空间。 */
static inline u64 GetCurrentProcess(void) {
    u64 r; SYS_RET0(SYS_S(SYS_GET_CURRENT_PROCESS), r); return (u64)r;
}
static inline pid_t GetCurrentProcessID(void) {
    u64 r; SYS_RET0(SYS_S(SYS_GET_CURRENT_PROC_ID), r); return (pid_t)r;
}
/* TerminateProcess(pid, code)：syscall 6
     pid = 0 或自己 → 自终止；其它 pid → 从调度器移除；返回 -1 = 没有这个 pid */
static inline int TerminateProcess(pid_t pid, int code) {
    u64 t0 = (u64)pid, t1 = (u64)(long)code, r;
    __asm__ volatile("movq %1, %%rdi; movq %2, %%rsi; movq $" SYS_S(SYS_TERMINATE_PROCESS)
                     ", %%rax; syscall; movq %%rax, %0"
                     : "=r"(r) : "m"(t0), "m"(t1)
                     : "rax", "rdi", "rsi", "rcx", "r11", "memory");
    return (int)r;
}
/* ExitProcess(code)：2 号 —— 结束当前进程（不用再绕 GetCurrentProcessID + TerminateProcess） */
static inline void ExitProcess(int code) {
    SYS1(SYS_S(SYS_EXIT), code);
}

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
    SYS6(SYS_S(SYS_NA_UNIMPL), x, y, w, h, color, 0);
}
static inline int CreateWindow(int x, int y, int w, int h, const char *title) {
    /* ★ 用**具体寄存器约束**（D=rsi 等）让编译器直接放到位：
       "D"=rdi "S"=rsi "d"=rdx。这样不需要在模板里 mov，也不会互相覆盖。 */
    u64 ret;
    __asm__ volatile(
        "movq %4, %%r10; movq %5, %%r8;"
        "movq $" SYS_S(SYS_CREATE_WINDOW) ", %%rax; syscall"
        : "=a"(ret)
        : "D"((u64)(long)x), "S"((u64)(long)y), "d"((u64)(long)w),
          "r"((u64)(long)h), "r"((u64)title)
        : "r10", "r8", "rcx", "r11", "memory");
    return (int)ret;
}
static inline void FillRect(int win, int x, int y, int w, int h, u32 color) {
    SYS6(SYS_S(SYS_NA_UNIMPL), win, x, y, w, h, color);
}
static inline int DestroyWindow(int win) {
    u64 r;
    SYS_RET1(SYS_S(SYS_DESTROY_WINDOW), win, r);
    return (int)r;
}
/* GetCurrentWindow()：17 号 —— 当前进程名下的窗口句柄（没有则 -1）
   注意：这是 HWND 那套编号，不是进程 ID */
static inline int GetCurrentWindow(void) {
    u64 r; SYS_RET0(SYS_S(SYS_GET_CURRENT_WINDOW), r); return (int)r;
}
/* GetActiveWindow()：17 号 —— 本进程**最近激活**的窗口句柄
   （Windows 同名的就是 HWND；不是进程句柄——进程句柄用 GetCurrentProcess） */
static inline int GetActiveWindow(void) {
    u64 r; SYS_RET0(SYS_S(SYS_GET_ACTIVE_WINDOW), r); return (int)r;
}
static inline int RenameWindow(int win, const char *name) {
    u64 h0 = (u64)(long)win, h1 = (u64)name, r;
    __asm__ volatile("movq %1, %%rdi; movq %2, %%rsi; movq $" SYS_S(SYS_RENAME_WINDOW)
                     ", %%rax; syscall; movq %%rax, %0"
                     : "=r"(r) : "m"(h0), "m"(h1)
                     : "rax", "rdi", "rsi", "rcx", "r11", "memory");
    return (int)r;
}
/* PollInput: 光标由内核 isr2c 维护，用户程序不需要轮询；留着占位 */
static inline void PollInput(void)        { SYS0(SYS_S(SYS_NA_UNIMPL)); }
