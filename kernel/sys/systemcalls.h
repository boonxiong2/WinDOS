//
// Created by Administrator on 2026/11/28.
//

#pragma once
int ep(u32 code) {
    /* rax 2 = ExitProcess(code)：结束当前进程
   —— Ring3 程序 → 销毁它的窗口 + 回内核；调度任务 → sched_kill
   （以前要先 GetCurrentProcessID 再 TerminateProcess，绕两步） */

    if (g_in_user) {
        int idx = -1;
        for (int t = g_wincnt - 1; t >= 0; t--)
            if (g_wins[t].sht && g_wins[t].sht != g_login_sht) { idx = t; break; }
        if (idx >= 0) win_kill(idx);
        { char db[80]; ksprintf(db, "[KERNEL/USER] ExitProcess(code=%d) -> back to kernel\n", (int)code); out_file_str(db); }
        proc_release(g_user_handle);
        user_kill();                       /* 不返回用户态 */
        return 0;
    }
    u32 me = sched_current_pid();
    if (me) sched_kill(me);
    return 0;

}
/* 3/4/5 = DisableMaximize / DisableMinimize / DisableClose
   参数是窗口句柄（和 RenameWindow/DestroyWindow 一样），并且只能改自己的窗口。
   —— 软限制：只影响窗口按钮，TerminateProcess 仍可结束进程。 */
int dis(u32 num, u64 vh) {
    int h = (int)vh;
    if (h < 0 || h >= g_wincnt) return -1;
    if (!g_wins[h].sht) return -1;
    u32 me = g_in_user ? g_user_pid : 0;
    if (g_wins[h].owner_pid != 0 && g_wins[h].owner_pid != me) return -1;  /* 不是你的窗口 */

    u32 bit = (num == 3) ? 4u : (num == 4 ? 2u : 1u);
    g_wins[h].chrome &= ~bit;
    win_redraw(h);
    { char db[72]; ksprintf(db, "[KERNEL/GUI] h=%d chrome=%x (syscall %d)\n",
                            h, g_wins[h].chrome, (int)num); out_file_str(db); }
    return 0;
}
u64 terp(u64 hProcess, u32 a1) {
    /* TerminateProcess(pid, code)：rdi=pid, rsi=code(忽略) */
    /* TerminateProcess(hProcess, code)：第一个参数是**进程句柄**（Win32 语义）
       hProcess = -1 或自己 → 终止自己 */
    handle_t h = (int)hProcess;
    if (h < 0) h = g_user_handle;               /* -1 = 当前进程 */
    u32 pid = (u32)handle_to_pid(h);
    if (pid == 0) return (u64)-1;               /* 无效句柄 */
    if (pid == g_user_pid && g_in_user) {
        int idx = -1;
        for (int t = g_wincnt - 1; t >= 0; t--)
            if (g_wins[t].sht && g_wins[t].sht != g_login_sht) { idx = t; break; }
        if (idx >= 0) win_kill(idx);
        { char db[80]; ksprintf(db, "[KERNEL/USER] TerminateProcess(h=%d pid=%d) -> back to kernel\n", h, (int)pid); out_file_str(db); }
        proc_release(h);
        user_kill();                            /* 不返回用户态 */
        return 0;
    }
    if (sched_kill(pid) == 0) {
        char db[64]; ksprintf(db, "[SCHED] killed pid=%d\n", (int)pid); out_file_str(db);
        proc_release(h);
        return 0;
    }
    return (u64)-1;                             /* 没有这个进程 */
}
 u64 gcp(void) {
    if (g_in_user) return (u64)(long long)g_user_handle;
    pid_t p = sched_current_pid();
    return (u64)(long long)(p ? pid_to_handle(p) : -1);
}
u64 gpid(void) {return (u64)(g_in_user ? g_user_pid : sched_current_pid());}
u64 getTicC(void) {return (u64)g_ticks * 10ull;}
int slp(u32 ms) {
    /* 用 u64 算 target：ms 接近 UINT32_MAX 时 (ms+9) 会溢出 */
    u64 target = (u64)g_ticks + ((u64)ms + 9) / 10;
    while ((u64)g_ticks < target) __asm__ volatile("sti; hlt; cli");
    return 0;
}
int getDTReso(u32 *w, u32 *h) {
    /* 校验的是**地址本身**（(u64)w），不是 *w（那是它指向的值，还没初始化）*/
    if (!user_ptr_ok((u64)w)) return (int)api_bad_ptr("GetDesktopResolution w", (u64)w);
    if (!user_ptr_ok((u64)h)) return (int)api_bad_ptr("GetDesktopResolution h", (u64)h);
    *w = (u32)g_hr2;
    *h = (u32)g_vr2;
    return 0;
}
int DbgPrt(const char *s) {
    if (!user_ptr_ok((u64)s)) return (int)api_bad_ptr("DebugPrint", (u64)s);
    out_file_str((char *)s);
    out_file_str("\n");
    return 0;
}
