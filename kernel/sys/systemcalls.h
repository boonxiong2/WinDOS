//
// Created by Administrator on 2026/11/28.
//

#pragma once
int k_exit_process(u32 code) {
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
int k_disable(u32 num) {
    /* 3/4/5 = DisableMaximize / DisableMinimize / DisableClose
   —— 软限制：只影响窗口按钮，管理员用 TerminateProcess 仍可结束进程 */

    u32 bit = (num == 3) ? 4u : (num == 4 ? 2u : 1u);
    int idx = -1;
    for (int i = g_wincnt - 1; i >= 0; i--) {
        if (g_wins[i].sht && g_wins[i].sht != g_login_sht) { idx = i; break; }
    }
    if (idx < 0) return (u64)-1;
    g_wins[idx].chrome &= ~bit;
    win_redraw(idx);
    { char db[64]; ksprintf(db, "[KERNEL/GUI] chrome=%x (syscall %d)\n",
                            g_wins[idx].chrome, (int)num); out_file_str(db); }
    return 0;

}
u64 TerminateProcess(u64 hProcess, u32 a1) {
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


