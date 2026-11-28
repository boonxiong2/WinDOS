/* dead_screen.h — A security screen when a problem has been detected in System level */
#pragma once
#include "../sys/stdkern.h"
#include "../sys/draw.h"    /* fill_rect_c（带裁剪） */
#include "blackbox.h"       /* 崩溃黑匣子：先落盘再画屏 */

/* 崩溃时要用的盘位（由 kernel.cpp 在 exfat_init 成功后填） */
extern int g_crash_ch, g_crash_dv;
extern u32 g_crash_part_lba;

/* 局部十六进制打印（不用 ksprintf——崩溃路径上不碰全局缓冲） */
static void ds_hex(char *dst, u64 v, int digits) {
    const char h[] = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0; i--) { dst[i] = h[v & 0xF]; v >>= 4; }
}
static int ds_str(char *dst, const char *s) { int n = 0; while (s[n]) { dst[n] = s[n]; n++; } return n; }

static void ds(const char *Error) {
    /* 崩溃处理程序自身必须安全，两条：
       (1) 不能信 g_fb/g_stride/disp_w()/disp_h()——它们就在 .bss 里紧挨着大缓冲，
           往往正是被踩坏的那批数据；g_fb 变野值会让 fill_screen 二次崩溃
       (2) 必须防重入——崩→ds()→再崩→ds()……递归到栈耗尽，把真正的现场盖掉 */
    static volatile int entered = 0;
    out_file_str("[KERNEL/CRITICAL/INFO]BSOD DETECTED");
    io_cli();
    if (entered) {
        g_crash.display_fail = 4;                 /* 重入：屏幕已经在画了 */
        crash_write(g_crash_ch, g_crash_dv, g_crash_part_lba,
                    g_crash.exfat_ok ? g_crash.exfat_ok : 99);
    }
    entered = 1;
    {
        u32 *fb = g_fb;
        u32 st = g_stride, W = disp_w(), H = disp_h();
        u64 fbv = (u64)fb;
        /* 显存指针 + 几何合法性检查：规范地址、4 字节对齐、宽高/步幅在合理范围 */
        int fb_ok = (((fbv >> 47) == 0) || ((fbv >> 47) == 0x1FFFF))
                    && (fbv & 3) == 0
                    && W > 0 && W <= 8192 && H > 0 && H <= 8192
                    && st >= W && st <= 8192;
        if (fb_ok) {
            fill_rect_c(fb, st, (int)W, (int)H, 0, 0, (int)W, (int)H, 0x00000000);   /* 带裁剪填充（兜底） */
            /* Win11 风格排版：标题 + 停止代码（原样，不加额外行） */
            put_str(fb, st, W/2-40 - 170, H/2, "Your device ran into a problem and needs to restart.", 0x00FFFFFF);
            char buf[160];
            sprintf(buf, "Stop code: %s", Error);
            put_str(fb, st, W/2-130, H-20, buf, 0x00FFFFFF);
            out_file_str("[KERNEL/CRITICAL/INFO]BSOD DREW");
            g_crash.display_fail = 0;            /* 画出来了 */
        } else {
            out_file_str("[KERNEL/CRITICAL/INFO]BSOD SKIPPED (display state unusable)");
            g_crash.display_fail = !(((fbv >> 47) == 0) || ((fbv >> 47) == 0x1FFFF)) ? 1
                                 : ((fbv & 3) != 0) ? 1
                                 : (W == 0 || W > 8192 || H == 0 || H > 8192) ? 2
                                 : 3;
            /* 画不出来 → 主动引爆 #DF#，让 DF 处理程序去写 CRASH.TXT。
               （ds 自己不做文件操作：这里内存已经是坏的状态，越少碰越安全） */
            __asm__ volatile("ud2");   /* 触发 #UD → 再崩 → #DF */
        }
    }
    /* 蓝屏画出来了：停在这里等用户重启，不写任何文件 */
    for (;;) { io_cli(); io_hlt(); }
}

/* ── #DF 专用：写 CRASH.TXT（由 exception.h 在 vec==8 时调用）──
   这是唯一落盘的地方。蓝屏画成功就不会走到这。 */
static void __attribute__((noreturn)) ds_df_dump(void) {
    crash_write(g_crash_ch, g_crash_dv, g_crash_part_lba,
                g_crash.exfat_ok ? g_crash.exfat_ok : 99);
}
