/* sys/gdt.h — 64-bit GDT + TSS (Ring 1 user mode!) */
#pragma once
#include "../drivers/pid.h"
#include "stdio.h"       /* ksprintf（jump_user 的调试日志）*/
#include "serial.h"   /* pid_alloc：给 Ring3 程序分配真 pid */
#include "../desk/page.h"  /* 用户栈动态分配 */
#include "../boot/types.h"

/* GDT layout matches SYSRET synthetic segments (NanOS convention):
   STAR user-CS base 0x18 → sysret CS=0x2B (gdt[5], DPL3 code64),
   SS=0x23 (gdt[4], DPL3 data). IRQ-return iretq also loads these. */
__attribute__((aligned(8))) static u64 gdt[12] = {
    0x0000000000000000,          // 0: null
    0x00AF9A000000FFFF,          // 1: kernel code  (0x08, DPL0, L=1)
    0x00CF92000000FFFF,          // 2: kernel data  (0x10, DPL0)
    0x00CFFA000000FFFF,          // 3: user code32 placeholder (0x18, DPL3; STAR base, never loaded)
    0x00CFF2000000FFFF,            // 4: user data Ring3 (0x20, DPL3) → sysret SS=0x23
    0x00AFFA000000FFFF,          // 5: user code64 Ring3 (0x28, DPL3, L=1) → sysret CS=0x2B
    0x0000000000000000,          // 6: TSS low  (0x30) — filled in gdt_init
    0x0000000000000000,          // 7: TSS high
    0x00AFBA000000FFFF,          // 8: user code Ring1 (0x40, DPL1) — legacy, unused with sysret
    0x00CFB2000000FFFF,            // 9: user data Ring1 (0x48, DPL1)
    0x0000000000000000,          // 10: spare
    0x0000000000000000           // 11: spare
};

/* x86-64 TSS: only RSP0 needed for interrupt entry from Ring 1 */
__attribute__((aligned(16))) static u8 tss[104];
/* #DF 的 IST 栈：三重故障前兆（#DF）用它跑，避免"栈已经被踩坏"导致连异常都进不去 */
static u8 df_stack[8192] __attribute__((aligned(16)));
static u64 tss_rsp0;

static void gdt_init() {
    /* TSS descriptor: 64-bit TSS type 0x89, base = &tss (RIP-relative!) */
    u64 tss_addr;
    __asm__ volatile("lea %1, %0" : "=r"(tss_addr) : "m"(tss[0]));
    u64 base = tss_addr, lim = 103;
    gdt[6] = (lim & 0xFFFF)            /* TSS now at gdt[6] (0x30) — sysret layout */
           | ((base & 0xFFFFFF) << 16)
           | (0x89ULL << 40)
           | (((base >> 24) & 0xFF) << 56);
    gdt[7] = (base >> 32) | (0ULL << 32);   // base 32-63
    {   u64 istp;
        __asm__ volatile("lea %1, %0" : "=r"(istp) : "m"(df_stack[0]));
        *(u64*)(tss + 36) = (istp + sizeof(df_stack)) & ~0xFULL;   /* IST1 = 栈顶 */ }

    u64 gdt_addr;
    __asm__ volatile("lea %1, %0" : "=r"(gdt_addr) : "m"(gdt[0]));  // RIP-relative!
    /* raw debug: GA<base32>-<lim> */
    { out8(0x3F8,'G'); out8(0x3F8,'A'); out8(0x3F8,':');
      for(int sh=28; sh>=0; sh-=4){ int n=((u32)gdt_addr>>sh)&0xF; out8(0x3F8, n<10?'0'+n:'A'+n-10); }
      out8(0x3F8,'-');
      for(int sh=12; sh>=0; sh-=4){ int n=(71>>sh)&0xF; out8(0x3F8, n<10?'0'+n:'A'+n-10); }
      out8(0x3F8,'\n'); }
    struct { u16 lim; u64 base; } __attribute__((packed)) gdtr = {
        sizeof(gdt)-1, gdt_addr
    };
    __asm__ volatile("lgdt %0" :: "m"(gdtr));
    __asm__ volatile(
        "mov %0, %%ax;"
        "mov %%ax, %%ds; mov %%ax, %%es; mov %%ax, %%ss;"
        "push %1; lea 1f(%%rip), %%rax; push %%rax; lretq; 1:"
        :: "i"(0x10), "i"(0x08) : "rax", "memory"
    );
}

/* set kernel stack for interrupts coming from Ring 1 */
static void tss_set_rsp0(u64 rsp0) {
    tss_rsp0 = rsp0;
    *(u64*)(tss + 4) = rsp0;   // RSP0 field in TSS
    __asm__ volatile("ltr %%ax" :: "a"((u16)0x30));   /* TSS now at gdt[6] (0x30) */
}

/* Ring1 user stack for call-gate entry (64-bit TSS has RSP1, no RSP3!) */
static void tss_set_rsp1(u64 rsp1) {
    *(u64*)(tss + 12) = rsp1;  // RSP1 field in TSS
}

/* jump to user code via SYSRET (iretq to Ring1/3 #GPs on QEMU 10/11 —
   verified with a clean multiboot kernel: sysret works, iretq doesn't).
   STAR user base 0x18 → sysret CS=0x2B (gdt[5]), SS=0x23 (gdt[4]).
   DS/ES must be loaded by user code itself (Ring3 can load DPL3 seg). */
/* ── 进用户态 / 从用户态被终止回来 ──
   关键：进用户态时把 TSS.RSP0 换成独立 ISR 栈，否则定时器中断帧会从内核栈顶
   往下压，踩掉这里保存的 jump_user 栈帧 → user_kill 的 ret 回到垃圾地址。 */
extern u64 g_user_kern_rsp;
extern volatile int g_in_user;
extern volatile int g_kill_user;
extern u32 g_user_pid;

static inline u64 tss_get_rsp0(void) { return *(u64*)(tss + 4); }

/* 入口保存 rsp（借 ret 返回调用者）；然后设置用户栈 + sysret */
static void __attribute__((naked)) user_enter(void *fn, void *ustack) {
    __asm__ volatile(
        "movq %rsp, g_user_kern_rsp(%rip)\n\t"
        "movl $1, g_in_user(%rip)\n\t"
        "movq %rdi, %rcx\n\t"
        "movq %rsi, %rsp\n\t"
        "movq $0x202, %r11\n\t"
        "sysretq\n\t"
    );
}

/* 从用户态拉回内核：切回内核栈，然后**直接跳到 back_to_kernel**（不回 jump_user）。
   原因：jump_user 用的是一条独立 ISR 栈，_start 的返回地址不在这条栈上，
   ret 出去会到垃圾地址。 */
extern "C" void back_to_kernel(void) __attribute__((noreturn));
static void __attribute__((naked)) user_kill(void) {
    __asm__ volatile(
        "movq g_user_kern_rsp(%rip), %rsp\n\t"
        "movl $0, g_in_user(%rip)\n\t"
        "movl $0, g_kill_user(%rip)\n\t"
        "call back_to_kernel\n\t"
        "ud2\n\t"
    );
}

/* jump_user：跳到任意地址（编译期函数 或 从盘上加载的映像入口）*/
static void jump_user(u64 user_entry, int ring) {
    void (*user_fn)(void) = (void (*)(void))user_entry;
    /* 用户栈：动态分配 16KB（4 页）。不够由程序自己 AllocMem 申请。
       保留指针便于将来 TerminateProcess 时归还。 */
    static u8 *user_stack = 0;
    if (!user_stack) user_stack = (u8*)page_alloc(4);
    if (!user_stack) { out_file_str("[KERNEL/USER] user stack alloc FAIL\n"); return; }
    u64 fn, rsp;
    __asm__ volatile("lea %1, %0" : "=r"(fn) : "m"(*user_fn));
    rsp = (u64)user_stack + 16384 - 8;
    /* EFER.SCE = 1 */
    __asm__ volatile("movl $0xC0000080, %%ecx; rdmsr; orl $1, %%eax; wrmsr"
                     ::: "eax", "ecx", "edx", "memory");
    /* STAR = user CS base 0x18 | kernel CS 0x08 */
    __asm__ volatile("movl $0xC0000081, %%ecx; xorl %%eax, %%eax;"
                     "movl $0x00180008, %%edx; wrmsr"
                     ::: "eax", "ecx", "edx", "memory");
    /* 建进程槽：拿到句柄（表下标）+ 分配 pid */
    extern handle_t g_user_handle;
    pid_t upid = 0;
    handle_t uh = proc_create(&upid, 0);   /* Ring3 程序还没有 Task 对象，先传 0 */
    if (uh < 0) { out_file_str("[KERNEL/USER] proc table full\n"); return; }
    g_user_pid = upid;
    g_user_handle = uh;
    g_in_user = 1;              /* GetCurrentProcess() 据此返回用户 pid */
    /* ★ 独立内核栈：Ring3 期间所有 syscall / 中断都在这条栈上跑。
       以前直接记 %rsp（= _start 的调用栈），syscall 的 14 个寄存器 + C 栈帧
       压进去就把 _start 的局部变量盖掉，ExitProcess 回内核后 ret 到垃圾。
       现在单独分配 16KB，只放一条假的返回地址。 */
    static u8 *kern_isr_stack = 0;
    if (!kern_isr_stack) kern_isr_stack = (u8*)page_alloc(4);
    if (!kern_isr_stack) { out_file_str("[KERNEL/USER] kern stack alloc FAIL\n"); return; }
    u64 ktop = (u64)kern_isr_stack + 16384;
    __asm__ volatile(
        "movq %2, g_user_kern_rsp(%%rip);"     /* syscall/中断切到独立内核栈 */
        "movq %0, %%rcx;"      /* user_fn */
        "movq %1, %%rsp;"      /* user stack — sysret does NOT set RSP! */
        "movq $0x202, %%r11;"  /* RFLAGS IF=1 */
        "sysretq"
        :: "r"(fn), "r"(rsp), "r"(ktop) : "rcx", "r11", "rsp", "memory");
    for(;;);  /* 正常不会回来 */
}
