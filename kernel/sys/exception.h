/* sys/exception.h — exception handlers → dead screen */
#pragma once
extern "C" volatile u32 user_marker;  /* iretq marker */
extern volatile u32 g_ticks;          /* PIT 计数（黑匣子要记崩溃时刻） */
extern volatile int g_in_user;         /* 崩溃时是否在 Ring3 */
#include "idt.h"
#include "../security/dead_screen.h"

static const char *exc_names[] = {
    "DIVIDE_BY_ZERO","DEBUG","NMI","BREAKPOINT","OVERFLOW",
    "BOUND_RANGE","INVALID_OPCODE","DEVICE_NOT_AVAILABLE","DOUBLE_FAULT",
    "COPROCESSOR_SEGMENT_OVERRUN","INVALID_TSS","SEGMENT_NOT_PRESENT",
    "STACK_SEGMENT_FAULT","GENERAL_PROTECTION_FAULT","PAGE_FAULT",
    nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,
    nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,
    "X87_FLOATING_POINT","ALIGNMENT_CHECK","MACHINE_CHECK","SIMD_FLOATING_POINT"
};

/* frame: [0]=vec, [1..15]=regs (rax..r15), [16]=original RIP */
/* stub pushes: num, rax, rcx, rdx, rbx, rbp, rsi, rdi, r8-r15 (r15 LAST, RDI points at it)
   → vec (num) sits at offset 15*8=120, NOT offset 0! Old struct read r15 as vec. */
struct ExcFrame {
    u64 r15, r14, r13, r12, r11, r10, r9, r8,
        rdi, rsi, rbp, rbx, rdx, rcx, rax, vec;
};

extern "C" void exc_handler(ExcFrame *f) {
    const char *name = (f->vec < 32 && exc_names[f->vec]) ? exc_names[f->vec] : "UNKNOWN";
    char dbg[96];
    ksprintf(dbg, "EXC %d (%s) F=%x", (int)f->vec, name, (u32)(u64)f);
    out_file_str(dbg);
    out_file_str("\n");
    /* dump raw frame: [0]=vec [1..15]=regs [16]=ret */
    for(int i=0;i<18;i++){
        u64 v=((u64*)f)[i];
        char h[48];
        ksprintf(h, " [%d]=%x", i, (u32)v);
        out_file_str(h);
    }
    out_file_str("\n");
    { char dbg[40]; ksprintf(dbg,"MARKER %x",(u32)user_marker); out_file_str(dbg); out_file_str("\n"); }
    if (f->vec == 14) {  /* #PF */
        u64 cr2v; __asm__ volatile("movq %%cr2, %0" : "=r"(cr2v));
        char dbg2[64]; ksprintf(dbg2,"[KERNEL/INFO] CR2=%x",(u32)cr2v); out_file_str(dbg2); out_file_str("\n");

        /* ── 借鉴 Linux handle_pte_fault 的分层判断 ──
           错误码 bit0: 0=页不存在 1=保护违规
                  bit1: 0=读 1=写
           Linux 的顺序是：页表没有 → 分配；页不在 → 换入；
                          页在但不可写 → COW；**都不是** → 只补访问位，直接返回。

           这里实现最后一层：页表项 present & 可写 & 这次是读
           → 说明只是访问位没置，补上就返回，不当崩溃处理。 */
        u64 _err;
        __asm__ volatile("movq 8(%%rbp), %0" : "=r"(_err));   /* 占位，见下面真取值 */
        (void)_err;
        int present = 0, write = 0;
        {   /* 错误码在 f 后面：raw[16]（has_err 布局）*/
            u64 *raw = (u64 *)f;
            u64 ec = raw[16];
            present = (int)(ec & 1);
            write   = (int)((ec >> 1) & 1);
        }
        /* 防无限循环：同一个 CR2 连续重试超过 5 次 → 认为是真崩溃，落回蓝屏 */
        static u64 last_cr2 = 0;
        static int retry_cnt = 0;
        if (cr2v != last_cr2) { last_cr2 = cr2v; retry_cnt = 0; }
        if (present && !write && retry_cnt < 5) {
            retry_cnt++;
            /* 页在、是读访问 → 访问位没置，内核补一位就能继续，不蓝屏 */
            out_file_str("[KERNEL/PF] present+read -> retry (no BSOD)\n");
            /* 把 PTE 的 Access/Dirty 位置 1：4 级页表下按 CR2 找到 PTE */
            {
                u64 pml4_i = (cr2v >> 39) & 0x1FF;
                u64 pdpt_i = (cr2v >> 30) & 0x1FF;
                u64 pd_i   = (cr2v >> 21) & 0x1FF;
                u64 pt_i   = (cr2v >> 12) & 0x1FF;
                u64 cr3; __asm__ volatile("movq %%cr3, %0" : "=r"(cr3));
                u64 *pml4 = (u64 *)(cr3 & ~0xFFFull);
                u64 *pdpt = (u64 *)(pml4[pml4_i] & ~0xFFFull);
                u64 pde   = pdpt[pdpt_i];
                if (pde & 1) {
                    if (pde & 0x80) {                    /* 2MB 大页 */
                        u64 *big = (u64 *)&pdpt[pdpt_i];
                        if (*big & 1) *big |= 0x20 | 0x40;   /* A | D */
                    } else {
                        u64 *pd = (u64 *)(pde & ~0xFFFull);
                        u64 pte_v = pd[pd_i];
                        if (pte_v & 1) pd[pd_i] = pte_v | 0x20 | 0x40;
                    }
                }
            }
            return;   /* iretq 回去重试 */
        }
    }
    /* full raw dump: f[15]=vec, f[16..22]=CPU frame (errcode/RIP/CS/RFLAGS[+SS/RSP])
       then the iretq frame (RIP,CS,RFLAGS,RSP,SS) below it */
    { u64 *raw = (u64*)f;
      for(int i=15;i<29;i++){ char h[32]; ksprintf(h,"[%d]=%x ",i,(u32)raw[i]); out_file_str(h); }
      out_file_str("\n"); }
    /* ★ 蓝屏显示有用信息：异常名 + RIP + 错误码（不再只显示 KERNEL_EXCEPTION）
       有错误码的异常（8,10-14,17）：[16]=errcode [17]=RIP；无：[16]=RIP [17]=CS */
    {
        int has_err = (f->vec==8 || (f->vec>=10 && f->vec<=14) || f->vec==17);
        u64 *raw = (u64*)f;
        u64 rip = raw[has_err ? 17 : 16];
        u64 err = raw[16];
        /* Windows 风格停止代码（异常 → Win 蓝屏代码）——直接用 Windows 的 */
        static const char *win_stopcodes[] = {
            "DIVIDE_BY_ZERO","KERNEL_EXCEPTION","NMI_HARDWARE_FAILURE","BREAKPOINT",
            "OVERFLOW","KERNEL_EXCEPTION","KERNEL_EXCEPTION","DEVICE_NOT_AVAILABLE",
            "DOUBLE_FAULT","KERNEL_EXCEPTION","KERNEL_STACK_INPAGE_ERROR","SEGMENT_NOT_PRESENT",
            "KERNEL_STACK_INPAGE_ERROR","KERNEL_EXCEPTION","PAGE_FAULT_IN_NONPAGED_AREA",
            nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,
            nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,
            "X87_FLOATING_POINT","ALIGNMENT_CHECK","MACHINE_CHECK_EXCEPTION","KERNEL_EXCEPTION"
        };
        const char *win = (f->vec < 32 && win_stopcodes[f->vec]) ? win_stopcodes[f->vec] : "KERNEL_EXCEPTION";

        /* ── 填黑匣子现场（不含指针，全是定长字段）── */
        g_crash.magic = CRASH_MAGIC;
        g_crash.seq = ++g_crash_seq;
        g_crash.vec = (u32)f->vec;
        g_crash.errcode = (u32)err;
        g_crash.rip = rip;
        g_crash.cs = raw[has_err ? 18 : 17];
        g_crash.rflags = raw[has_err ? 19 : 18];
        g_crash.rsp = raw[has_err ? 20 : 19];
        g_crash.ticks = (u32)g_ticks;
        g_crash.in_user = (u32)g_in_user;
        {   u64 c2, c3;
            __asm__ volatile("movq %%cr2, %0" : "=r"(c2));
            __asm__ volatile("movq %%cr3, %0" : "=r"(c3));
            g_crash.cr2 = c2; g_crash.cr3 = c3;
        }
        g_crash.display_fail = 0xFF;    /* ds() 会改写：0=画了 1=指针废 2=宽高 3=步幅 4=重入 */
        /* 停止代码 + 一句话原因 */
        {   int k = 0;
            const char *s = win;
            while (*s && k < 47) g_crash.stop_code[k++] = *s++;
            g_crash.stop_code[k] = 0;
        }
        {   int k = 0;
            const char *s = ("exception "); 
            while (*s && k < 30) g_crash.reason[k++] = *s++;
            s = name;
            while (*s && k < 62) g_crash.reason[k++] = *s++;
            g_crash.reason[k] = 0;
        }
        {   /* detail：向量/错误码/RIP/CR2 摘要（十六进制手写，ksprintf 无 %016lx 对齐） */
            const char hexd[] = "0123456789ABCDEF";
            int k = 0;
            const char *lbl = "vec=";
            while (*lbl) g_crash.detail[k++] = *lbl++;
            g_crash.detail[k++] = hexd[(f->vec >> 4) & 15];
            g_crash.detail[k++] = hexd[f->vec & 15];
            lbl = " err="; while (*lbl) g_crash.detail[k++] = *lbl++;
            for (int sh = 60; sh >= 0; sh -= 4) g_crash.detail[k++] = hexd[(err >> sh) & 15];
            lbl = " rip="; while (*lbl) g_crash.detail[k++] = *lbl++;
            for (int sh = 60; sh >= 0; sh -= 4) g_crash.detail[k++] = hexd[(rip >> sh) & 15];
            lbl = " cr2="; while (*lbl) g_crash.detail[k++] = *lbl++;
            for (int sh = 60; sh >= 0; sh -= 4) g_crash.detail[k++] = hexd[(g_crash.cr2 >> sh) & 15];
            lbl = " ticks="; while (*lbl) g_crash.detail[k++] = *lbl++;
            for (int sh = 28; sh >= 0; sh -= 4) g_crash.detail[k++] = hexd[((u32)g_ticks >> sh) & 15];
            lbl = " ring3="; while (*lbl) g_crash.detail[k++] = *lbl++;
            g_crash.detail[k++] = (char)('0' + (g_crash.in_user ? 1 : 0));
            g_crash.detail[k] = 0;
        }
        /* 写盘前先校验 exFAT 元数据——结果进 exfat_ok */
        g_crash.exfat_ok = crash_check_exfat(g_crash_ch, g_crash_dv, g_crash_part_lba);

        /* ★ #DF 才写 CRASH.TXT：蓝屏画不出来时走到这里，把现场落盘后 Triple Fault。
           普通崩溃（#PF/#GP…）画完屏就停住，不写任何文件。 */
        if (f->vec == 8) {
            out_file_str("[KERNEL/CRITICAL] #DF -> dump CRASH.TXT\n");
            ds_df_dump();      /* 内部写完就 Triple Fault，不返回 */
        }

        ds(win);
    }
}

extern "C" void exc0(), exc1(), exc2(), exc3(), exc4(), exc5(), exc6(), exc7();
extern "C" void exc8(), exc9(), exc10(), exc11(), exc12(), exc13(), exc14();
extern "C" void exc16(), exc17(), exc18(), exc19();

// Register exception handlers (0-31) to dead screen
static void exc_init() {
    void (*tbl[32])() = {0};
    tbl[0]=exc0; tbl[1]=exc1; tbl[2]=exc2; tbl[3]=exc3;
    tbl[4]=exc4; tbl[5]=exc5; tbl[6]=exc6; tbl[7]=exc7;
    tbl[8]=exc8; tbl[9]=exc9; tbl[10]=exc10; tbl[11]=exc11;
    tbl[12]=exc12; tbl[13]=exc13; tbl[14]=exc14;
    tbl[16]=exc16; tbl[17]=exc17; tbl[18]=exc18; tbl[19]=exc19;
    for(int i=0;i<32;i++) if(tbl[i]) set_gate(i, (void*)tbl[i]);
    idt[8].ist = 1;          /* #DF 用 IST1：栈被踩坏时仍能进来打 RIP/CR2 */
}
