/* desk/sched.h — 协作式轮转调度器（最小可用版）
   与旧 desk/task.h 的区别：切换代码按 SysV ABI 正确保存 callee-saved 寄存器
   （rbx/rbp/r12-r15），任务栈帧布局与 sched_switch 的 pop 顺序严格对应。

   约定：
     - task 0 = main（调用 sched_init() 的那条执行流），它的 rsp 在第一次
       sched_yield() 时被保存
     - 任务里必须显式 sched_yield()（协作式，不做抢占）
     - 任务函数返回前必须调用 sched_exit()；直接 return 会跳到垃圾地址
     - sched_kill(pid)：把任务标记为 free，之后不再被调度（供 TerminateProcess 用）
*/
#pragma once
#include "../boot/types.h"
#include "../sys/serial.h"
#include "page.h"

#define SCHED_MAX    8
#define SCHED_STACK_PAGES_DEFAULT 4     /* 默认 4 页 = 16KB */
#define SCHED_STACK_PAGES_MAX     1024  /* 上限 4MB（1024 页）*/
#define TASK_NAME_MAX 32

struct Task {
    u64  rsp;        /* 保存的栈指针 */
    u8  *stack;      /* 栈底（page_alloc 分配）*/
    u32  stack_pages;/* 这条栈占了几页（归还时用，不能写死）*/
    int  state;      /* 0=free 1=ready 2=running */
    u32  pid;
    char name[TASK_NAME_MAX];   /* 名字副本（调用方的字符串随时可能失效）*/
};

static Task g_tasks[SCHED_MAX];
static int  g_cur = -1;
static int  g_sched_ready = 0;
/* pid 由 drivers/pid.h 统一分配（不再是调度器私有的计数器）*/

/* 保存当前上下文 → *save；切换到 next 的上下文
   AT&T 语法；参数：rdi=&save, rsi=next_rsp */
static void __attribute__((naked)) sched_switch(u64 *save, u64 next) {
    __asm__ volatile(
        "push %rbx\n\t"
        "push %rbp\n\t"
        "push %r12\n\t"
        "push %r13\n\t"
        "push %r14\n\t"
        "push %r15\n\t"
        "mov %rsp, (%rdi)\n\t"   /* 保存旧 rsp */
        "mov %rsi, %rsp\n\t"     /* 换栈 */
        "pop %r15\n\t"
        "pop %r14\n\t"
        "pop %r13\n\t"
        "pop %r12\n\t"
        "pop %rbp\n\t"
        "pop %rbx\n\t"
        "ret\n\t"
    );
}

static void sched_init(void) {
    for (int i = 0; i < SCHED_MAX; i++) {
        g_tasks[i].state = 0; g_tasks[i].rsp = 0;
        g_tasks[i].stack = 0; g_tasks[i].stack_pages = 0;
        g_tasks[i].name[0] = 0; g_tasks[i].pid = 0;
    }
    /* task 0 = main：rsp 在第一次 yield 时填 */
    g_tasks[0].state = 2;
    { int k = 0; const char *nm = "main"; while (nm[k] && k < TASK_NAME_MAX-1) { g_tasks[0].name[k] = nm[k]; k++; } g_tasks[0].name[k] = 0; }
    g_tasks[0].pid = 0;
    g_cur = 0;
    g_sched_ready = 1;
}

/* 建任务（可指定栈页数）。返回 pid；失败返回 SCHED_CREATE_FAIL。
   返回值选 u32 是因为 pid_t 是 u32；0 也可能是合法 pid（main），
   所以失败值用 0xFFFFFFFF，调用方判 == SCHED_CREATE_FAIL 即可。 */
#define SCHED_CREATE_FAIL 0xFFFFFFFFu

static u32 sched_create_ex(void (*entry)(void), const char *name, u32 stack_pages) {
    if (!g_sched_ready || !entry) return SCHED_CREATE_FAIL;
    /* 参数校验：0 页 / 超上限 一律拒绝（否则 page_alloc 内部会溢出或卡死）*/
    if (stack_pages == 0 || stack_pages > SCHED_STACK_PAGES_MAX) {
        char db[72]; ksprintf(db, "[SCHED] bad stack_pages=%d\n", (int)stack_pages);
        out_file_str(db);
        return SCHED_CREATE_FAIL;
    }
    for (int i = 1; i < SCHED_MAX; i++) {
        if (g_tasks[i].state != 0) continue;
        Task *t = &g_tasks[i];

        /* ① 先分配栈（失败就直接返回，槽位还没动，不需要回滚）*/
        u8 *stk = (u8*)page_alloc(stack_pages);
        if (!stk) {
            char db[96]; ksprintf(db, "[SCHED] stack alloc FAIL %d pages for %s\n",
                                  (int)stack_pages, name ? name : "?");
            out_file_str(db);
            return SCHED_CREATE_FAIL;
        }

        /* ② 名字截断拷贝（不 strcpy 整个串）*/
        int k = 0;
        if (name) { while (name[k] && k < TASK_NAME_MAX - 1) { t->name[k] = name[k]; k++; } }
        t->name[k] = 0;

        /* ③ 填字段（到这里不会失败了）*/
        t->stack = stk;
        t->stack_pages = stack_pages;
        t->pid = pid_alloc();
        t->state = 1;

        /* ④ 栈帧（从低到高）：r15 r14 r13 r12 rbp rbx ret —— 与 sched_switch 的 pop 对应
              ABI 要求：进函数时 rsp % 16 == 8（call 压了 8 字节返回地址）。
              这里栈顶是 16 对齐的，压 7 个 u64 = 56 字节 → rsp = top-56，
              top 是 16 对齐 → top-56 ≡ 8 (mod 16) ✓ 正好符合"ret 到了函数入口"。*/
        u64 *sp = (u64*)((u64)stk + (u64)stack_pages * 4096);
        *(--sp) = (u64)entry;   /* ret 目标 —— 弹到这里就等于 call 进来了 */
        *(--sp) = 0;            /* rbx */
        *(--sp) = 0;            /* rbp */
        *(--sp) = 0;            /* r12 */
        *(--sp) = 0;            /* r13 */
        *(--sp) = 0;            /* r14 */
        *(--sp) = 0;            /* r15 */
        t->rsp = (u64)sp;

        { char db[96]; ksprintf(db, "[SCHED] created %s pid=%d stack=%lx %d pages\n",
                                t->name, (int)t->pid, (u32)(u64)stk, (int)stack_pages);
          out_file_str(db); }
        return t->pid;
    }
    return SCHED_CREATE_FAIL;   /* 没空槽 */
}

/* 兼容旧调用点：默认 4 页 */
static u32 sched_create(void (*entry)(void), const char *name) {
    return sched_create_ex(entry, name, SCHED_STACK_PAGES_DEFAULT);
}

/* 让出 CPU：优先给下一个 ready 任务，没有就回 main */
static void sched_yield(void) {
    if (!g_sched_ready) return;
    int prev = g_cur;
    int next = -1;
    for (int k = 1; k < SCHED_MAX; k++) {
        int idx = (prev + k) % SCHED_MAX;
        if (idx == 0) continue;
        if (g_tasks[idx].state == 1) { next = idx; break; }
    }
    if (next < 0) {
        if (prev == 0) return;          /* main 且没人可跑 → 直接返回 */
        next = 0;                        /* 回 main */
    }
    if (g_tasks[prev].state == 2) g_tasks[prev].state = 1;
    if (prev != 0 && g_tasks[prev].state == 0) { /* 已被 kill：不回队列 */ }
    if (g_tasks[next].state == 0) return;
    g_tasks[next].state = 2;
    g_cur = next;
    sched_switch(&g_tasks[prev].rsp, g_tasks[next].rsp);
}

/* 任务结束：标记 free 并让出（不会返回）*/
static void sched_exit(void) {
    int me = g_cur;
    if (me > 0) {
        g_tasks[me].state = 0;
        /* 栈不能在这里 free —— 我们还站在这条栈上执行。
           留给下一次 sched_create 复用，或由 sched_kill 回收。 */
    }
    sched_yield();
    for (;;) __asm__ volatile("hlt");   /* 理论上到不了 */
}

/* 结束某个任务（TerminateProcess 用）。返回 0 成功，-1 没这个任务 */
static int sched_kill(u32 pid) {
    for (int i = 1; i < SCHED_MAX; i++) {
        if (g_tasks[i].pid != pid || g_tasks[i].state == 0) continue;
        g_tasks[i].state = 0;              /* 不再被调度 */
        if (g_tasks[i].stack) {            /* 归还动态栈（用记录的实际页数）*/
            page_free(g_tasks[i].stack, g_tasks[i].stack_pages);
            g_tasks[i].stack = 0;
            g_tasks[i].stack_pages = 0;
        }
        g_tasks[i].rsp = 0;
        g_tasks[i].pid = 0;
        g_tasks[i].name[0] = 0;
        return 0;
    }
    return -1;
}

/* 当前任务的 pid（main = 0）*/
static u32 sched_current_pid(void) {
    if (g_cur < 0) return 0;
    return g_tasks[g_cur].pid;
}

static int sched_alive(void) {
    int n = 0;
    for (int i = 1; i < SCHED_MAX; i++) if (g_tasks[i].state) n++;
    return n;
}
