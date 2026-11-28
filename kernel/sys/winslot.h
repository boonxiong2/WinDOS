/* sys/winslot.h — 窗口槽（WinSlot）
 *
 * 从 kernel.cpp 抽出来：isr.h 点击窗口时要激活对应槽，
 * 而 isr.h 不能 include kernel.cpp。
 *
 * 句柄 = 它在 g_wins[] 里的下标。
 */
#pragma once
#include "../boot/types.h"
#include "../window/window.h"

#define MAX_WINS 8

struct WinSlot {
    struct SHEET *sht;      /* 0 = 当前不在合成链里（最小化/已移除）*/
    u32 *buf; int bw, bh; u32 col_inv;
    int x, y;               /* 最近一次位置（还原用）*/
    int maxed;              /* 是否最大化 */
    struct SHEET *maxsht;   /* 最大化用的独立图层 */
    u32 *maxbuf; u32 maxbuf_pages;   /* 最大化缓冲（来自动态堆）*/
    const char *title; int min;
    u32 chrome;             /* 1=可关闭 2=可最小化 4=可最大化 */
    u32 owner_pid;          /* 归属进程；0 = 内核窗口（登录/演示）*/
    u32 buf_pages;          /* buf 占的页数（动态分配，销毁时归还）*/
    u32 active;             /* 1 = 活动（标题黑字、可接受输入）；0 = 非活动（灰字）*/
    u32 active_tick;        /* 最后激活时刻（g_ticks）——GetActiveWindow 用 */
    char title_store[48];   /* RenameWindow 用：标题副本（title 指向这里）*/
};
