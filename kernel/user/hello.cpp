/* user/hello.cpp — runs in Ring 3 (user mode) */
#include "../sys/log.h"
#include "../sys/serial.h"
#include "../boot/types.h"
#include "../WinDOS.h"   /* Win32-style API lives here */

extern "C" void user_main(void);
/* 编进内核时用内核的 user_marker；作为独立程序（APP.BIN）时自己定义一份 */
#ifndef STANDALONE_APP
extern "C" volatile u32 user_marker;  /* sysret marker */
#else
extern "C" volatile u32 user_marker = 0;
#endif

/* ═══════════════════════════════════════════════════
 * hello.cpp — 用户态（Ring 3）程序
 * 运行方式：登录界面输入用户名按回车 → jump_user(user_main) →
 *           sysret 指令降到 Ring 3 执行 user_main
 * 当前内容：
 *   1. 写 user_marker（验证确实在用户态——%ss: 前缀绕开 DS 限制）
 *   2. syscall 1 打印 "HELLO FROM RING3"（验证 syscall 通路）
 *   3. 死循环空转——鼠标/窗口全由内核中断(isr2c)处理，用户程序不用管
 * ═══════════════════════════════════════════════════ */
extern "C" void user_main(void) {
    /* 注意：QEMU 上 Ring3 不能 mov 到 DS（#GP）——访问数据用 %ss: 前缀
       （SS=0x23 是 sysret 合成的用户数据段，DPL=3 合法） */
    __asm__ volatile("movl $0xDEADBEEF, %%ss:%0" :: "m"(user_marker) : "memory");
    /* syscall test: SYS_WRITE(1, "HELLO FROM RING3\n") — kernel prints to COM1.
       syscall preserves RAX/RDI (RCX/R11 clobbered by CPU). */
    __asm__ volatile(
        "movq $1, %%rax;"
        "leaq msg(%%rip), %%rdi;"
        "syscall"
        :: : "rax", "rdi", "rcx", "r11", "memory");
    /* 窗口按钮软限制演示：三个 API 各调一次（syscall 3/4/5）*/
    int h0 = CreateWindow(200, 120, 500, 300, "Example");   /* 存句柄，改名要用 */
    Sleep(3000);
    DisableMaximize(h0);      /* 参数是窗口句柄——只能用自己进程的窗口 */
    DisableMinimize(h0);
    DisableClose(h0);
    Sleep(3000);
    RenameWindow(h0, "Renamed");                   /* 用句柄改名（GetCurrentWindow 已移除）*/
    Sleep(3000);                                   /* 留 3 秒看清楚标题变了 */
    WriteConsole("CHROME APIS OK\n");

    WriteConsole("NOW TERMINATE (close disabled)\n");
    {
        pid_t me = GetCurrentProcessID();        /* syscall 18：进程 ID */
        char buf[48]; int n = 0;
        const char *pre = "MY PID = ";
        while (pre[n]) { buf[n] = pre[n]; n++; }
        buf[n++] = (char)('0' + (me % 10));
        buf[n++] = '\n'; buf[n] = 0;
        WriteConsole(buf);
        ExitProcess(0);                          /* syscall 2：显式退出 */
    }

    /* idle loop: mouse is handled by isr2c (kernel), so no polling API —
       just spin; PIT IRQs (IF=1) keep firing: isr20 → sysretq back. */
    volatile u64 n = 0;
    for(;;) {
        n++;
    }
}
/* user .rodata — string for SYS_WRITE (kernel reads it in Ring0, DS ok) */
extern "C" const char msg[] = "HELLO FROM RING3\n";
