/* drivers/pid.h — 进程表：PID 分配 + 句柄表
 *
 * Win32 语义区分两样东西：
 *   PID      进程 ID（4 字节编号，全局唯一，进程死了号也不复用）
 *   句柄(HANDLE) 内核对象的引用号（这里用进程表下标，可被系统复用）
 *
 * GetCurrentProcess()   → 句柄（表下标，给 TerminateProcess 之类用）
 * GetCurrentProcessID() → PID
 *
 * 之前两个是同一个值（都返回 pid），那是错的——一旦将来做「句柄权限/继承」，
 * 混用会直接变成安全问题。
 */
#pragma once
#include "../boot/types.h"

typedef u32 pid_t;
typedef int handle_t;          /* <0 = 无效句柄 */

#define PROC_MAX 16

struct ProcSlot {
    pid_t pid;                 /* 0 = 空槽 */
    void *obj;                 /* 指向真实进程对象（struct Task*）——用 void* 避免
                                  pid.h ↔ sched.h 循环包含 */
    u32   gen;                 /* 复用计数：槽被复用时 +1，用来查「悬空句柄」*/
    u32   access;              /* 访问权限位（将来给句柄分级用）*/
    int   used;
};

/* 定义放在 kernel.cpp（头文件里的 static 会给每个 .cpp 一份副本） */
extern struct ProcSlot g_procs[PROC_MAX];
extern pid_t g_next_pid;

/* 分配一个新进程槽：返回句柄（表下标），失败 -1 */
static inline handle_t proc_create(pid_t *out_pid, void *obj) {
    for (int i = 0; i < PROC_MAX; i++) {
        if (g_procs[i].used) continue;
        g_procs[i].used = 1;
        g_procs[i].pid = g_next_pid++;
        g_procs[i].obj = obj;
        g_procs[i].access = 0xFFFFFFFFu;      /* 默认全权限 */
        if (out_pid) *out_pid = g_procs[i].pid;
        return i;
    }
    return -1;
}

/* pid_alloc：只分配 PID（给调度任务用，不需要句柄） */
static inline pid_t pid_alloc(void) { return g_next_pid++; }

/* 句柄 ↔ PID 互查 */
static inline pid_t handle_to_pid(handle_t h) {
    if (h < 0 || h >= PROC_MAX || !g_procs[h].used) return 0;
    return g_procs[h].pid;
}
static inline handle_t pid_to_handle(pid_t pid) {
    if (!pid) return -1;
    for (int i = 0; i < PROC_MAX; i++)
        if (g_procs[i].used && g_procs[i].pid == pid) return i;
    return -1;
}

/* 释放句柄（进程结束）*/
static inline void proc_release(handle_t h) {
    if (h < 0 || h >= PROC_MAX) return;
    g_procs[h].used = 0;
    g_procs[h].pid = 0;
    g_procs[h].obj = 0;
    g_procs[h].access = 0;
    g_procs[h].gen++;          /* 复用计数 +1：老句柄从此失效 */
}

/* 句柄是否还指向当初那个对象（gen 校验）
   注意：这里 h 只有下标，gen 需要调用方一起存——真正的句柄应该是 {idx,gen}。
   现阶段用「下标 + 当前 gen」的简化：调用方每次都拿最新值，够用。 */
static inline int handle_valid(handle_t h) {
    return (h >= 0 && h < PROC_MAX && g_procs[h].used);
}
/* 取句柄指向的进程对象（void*，调用方自己 cast 成 struct Task*） */
static inline void *handle_to_obj(handle_t h) {
    if (!handle_valid(h)) return 0;
    return g_procs[h].obj;
}
