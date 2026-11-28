/* ============================================================
 * kernel.cpp — WinDOS 内核主文件（UEFI 64 位，clang 编译）
 * 职责：启动初始化（页表/中断/键盘鼠标）、图层窗口系统、登录界面、
 *       跳转用户态（Ring3 sysret）、系统调用分发（syscall）
 * 图层系统见 window.h（原版 haribote sheet.c 移植）
 * 鼠标处理见 sys/isr.h（isr2c 中断内直接处理）
 * ============================================================ */
#include "WinDOS.h"
#include "sys/stdkern.h"
#include "sys/winslot.h"   /* struct WinSlot（必须早于 g_wins 数组声明和 sizeof）*/


NVMeDev g_nvme;   /* nvme.h 里是 extern：全部 .cpp 共用这一份 */
volatile u64 *g_iosq = 0;
volatile u64 *g_iocq = 0;
u32 g_iosq_tail = 0, g_iocq_head = 0, g_iocq_phase = 1;

/* ── 文件日志：exFAT 挂上后把日志写进盘上的 WINDOS.LOG（16KB 缓冲批量写）── */
static u8 g_flog[16384];
static u32 g_flog_len = 0;
static void filelog_flush(void) {
    if (g_flog_len == 0) return;
    /* 写整个缓冲（不是增量）——否则文件每次只剩最后一小段。
       16KB 够装完整启动日志；满了就不再收新的（保留最早的）。 */
    exfat_write_file("WINDOS.LOG", g_flog, g_flog_len);
}
static void filelog_sink(const char *s) {
    while (*s) {
        if (g_flog_len >= sizeof(g_flog)) return;      /* 缓冲满：丢弃后续（保留最早 16KB）*/
        g_flog[g_flog_len++] = (u8)*s++;
    }
}
 /* 日志落盘（NVMe 裸扇区 sink；out_str 双写串口+盘）*/

struct BootInfo { u64 fb_base, fb_size; u32 hr, vr, stride, px_fmt; u16 tm_year; u8 tm_mon, tm_mday, tm_hour, tm_min, tm_sec;
                  /* ── 引导盘位置：UEFI（引导器）填的，不是内核猜的 ── */
                  u32 ctrl_kind, pci_addr, part_lba, part_size; u32 ata_ch, ata_dv;
                  u64 heap_base, heap_size; };

IdtEntry idt[256];
Fifo mfifo, kfifo;



// 鼠标光标形状（硬编码字符画）：b=黑色边缘 o=白色填充 /=透明
// 每个字符 = 一个像素（16x18 的箭头光标）
static const char cs[16][19] = {
    "b/////////////////",
    "bb////////////////",
    "bob///////////////",
    "boob//////////////",
    "booob/////////////",
    "boooob////////////",
    "booooob///////////",
    "boooooob//////////",
    "booooooob/////////",
    "boooooooob////////",
    "booooobbbbb///////",
    "bobboob///////////",
    "bb/boob///////////",
    "b///boob//////////",
    "////boob//////////",
    "/////bb///////////"
};


// 窗口关闭按钮（X）形状（14x16 字符画）：O=边框 $=阴影 @=黑色X Q=白色
// draw_win 里把这个按钮画到窗口右上角
static const char closebtn[14][17]={
    "OOOOOOOOOOOOOOOO",
    "OQQQQQQQQQQQQQ$O",
    "OQQQQQQQQQQQQQ$O",
    "OQQQ@QQQQQ@QQQ$O",
    "OQQQQ@QQQ@QQQQ$O",
    "OQQQQQ@Q@QQQQQ$O",
    "OQQQQQQ@QQQQQQ$O",
    "OQQQQQ@Q@QQQQQ$O",
    "OQQQQ@QQQ@QQQQ$O",
    "OQQQ@QQQQQ@QQQ$O",
    "OQQQQQQQQQQQQQ$O",
    "OQQQQQQQQQQQQQ$O",
    "O$$$$$$$$$$$$$$O",
    "OOOOOOOOOOOOOOOO"
};
// ── Cursor direct draw (no sheet) ──
static void cursor_draw(u32 *fb, u32 st, int x, int y) {
    // 所以写这个函数干什么？
}
static void cursor_erase(u32 *fb, u32 stride, Cursor *c, u32 hr, u32 vr) {
    // 卧槽这代码不注释整个汐统直接崩
    /*
    for (u32 dy = 0; dy < 16; dy++) {
        u32 bg = ((u32)c->y + dy >= vr - 40) ? 0 : 0x00008080;
        for (u32 dx = 0; dx < 18; dx++) {
            int px = c->x + (int)dx;
            if (px < 0 || (u32)px >= hr) continue;
            fb[(c->y + dy) * stride + px] = bg;
        }
    }
    */
}
// 画一个窗口到像素缓冲 buf：
//   1. 整窗填充浅灰背景(0xC0C0C0)
//   2. 顶部 24px 画标题栏（白底+深灰边框）
//   3. 写标题文字 + 右上角关闭按钮
// 注意：只画进 buf（图层缓冲），显示到屏幕靠图层刷新（sheet_refresh）
struct SHEET *g_shadow_shts[8];   /* ★ 阴影层列表（半透明合成）——刷新联动（window.h extern） */
int g_shadow_cnt;

static void draw_win(u32 *buf, int w, int h, const char *title) {
    for(int y=0;y<h;y++)for(int x=0;x<w;x++)buf[y*w+x]=0x00C0C0C0;
    for(int y=0;y<24;y++)for(int x=0;x<w;x++)buf[y*w+x]=(y<2||x<2||x>=w-2)?0x00404040:0x00FFFFFF;  // white title bar
    put_str(buf,w,5,4,title,0x00000000);  // black title text
    // Close button (14x16) at top-right: position xsize-21, y=5
    for(int y=0;y<14;y++)for(int x=0;x<16;x++){
        char p=closebtn[y][x];
        u32 col=0x00FFFFFF;  // white
        if(p=='@') col=0x00000000;  // black X
        buf[(5+y)*w+(w-21+x)]=col;
    }
}

/* 带渐变阴影的窗口——Win11 式"贴边投影"：
   窗口内容不偏移；阴影围绕四边，从窗口边缘（0 距离）向外渐变淡出
   （近边深 α=0x50 → 外边 α=0——半透明——需要图层系统 alpha 混合） */
#define SHADOW 16  /* 阴影边距（continue 坑已修——16 安全） */
/* UI 缩放：FHD(1920x1080) 下窗口和字都太小 → 2×（点阵最近邻放大）。
   跑 800x600 时把它设回 1 即可（缓冲区尺寸也跟着这个常量走） */
#define UI_SCALE 2
/* 光标尺寸（源图 18x16，按 UI_SCALE 放大）——isr.h 里的边界钳位也要跟这个一致 */
#define CUR_W (18 * UI_SCALE)
#define CUR_H (16 * UI_SCALE)
/* 登录窗口几何：字放大 2×（16x32）后按内容裁剪——不做整窗等比放大，否则太占屏 */
#define LOGIN_W  560          /* 窗口内容宽 */
#define LOGIN_H  150          /* 窗口内容高 */
#define LOGIN_BX 176          /* 输入框（窗口坐标）x / y / 宽 / 高 */
#define LOGIN_BY 56
#define LOGIN_BW 360
#define LOGIN_BH 40

/* s = UI 缩放（1=原尺寸；FHD 下用 UI_SCALE=2：标题栏/关闭钮/标题字一起放大）
   注：阴影带宽 SHADOW 不缩放（它同时被光标/拖拽/刷新联动引用，改动面太大） */
/* 绘制时的"当前窗口是否活动"——draw_win_shadow 用它决定标题颜色。
   用全局而不是加参数：调用点太多（登录窗/演示窗/CreateWindow/win_redraw）。*/
static u32 g_draw_active = 1;
/* 登录窗口是否活动（非活动时：标题灰、不显示光标、不接受键盘输入）*/
u32 g_login_active = 1;
/* 输入框是否聚焦：只有点在输入框区域内才为 1（点窗口别处不显示光标）*/
u32 g_login_focus_edit = 0;
/* 登录输入缓冲（原来是 _start 的局部 static，login_set_active 也要访问 → 提到文件作用域）*/
char login_buf[32];
int  login_len = 0;

static void draw_win_shadow(u32 *buf, int w, int h, const char *title, int s, u32 chrome) {
    int W = w + 2 * SHADOW, H = h + 2 * SHADOW;
    /* 内容区 + 标题栏：全部走带裁剪的矩形填充（原来手写循环——越界就踩别的全局变量） */
    fill_rect_c(buf, W, W, H, SHADOW, SHADOW, w, h, 0x00C0C0C0);                 /* 内容区（居中，四周留阴影带） */
    fill_rect_c(buf, W, W, H, SHADOW, SHADOW, w, 24 * s, 0x00FFFFFF);            /* 标题栏白底 */
    fill_rect_c(buf, W, W, H, SHADOW, SHADOW, w, 2 * s, 0x00404040);             /* 标题栏上边框 */
    fill_rect_c(buf, W, W, H, SHADOW, SHADOW, 2 * s, 24 * s, 0x00404040);        /* 左边框 */
    fill_rect_c(buf, W, W, H, SHADOW + w - 2 * s, SHADOW, 2 * s, 24 * s, 0x00404040);  /* 右边框 */
    /* 标题字：活动窗口黑字，非活动灰字（Inactive 状态）*/
    put_str_cs(buf, W, W, H, 5 * s + SHADOW, 4 * s + SHADOW, title,
               g_draw_active ? 0x00000000 : 0x00808080, s);
    for (int y = 0; y < 14 * s; y++)
        for (int x = 0; x < 16 * s; x++) {
            int px = w - 21 * s + x + SHADOW, py = 5 * s + y + SHADOW;
            if (px >= 0 && px < W && py >= 0 && py < H) {    /* 关闭钮也加界检查 */
                u32 fg = (chrome & 1) ? 0x00000000 : 0x00AAAAAA;   /* 1=可关闭 */
                buf[py * W + px] = (closebtn[y / s][x / s] == '@') ? fg : 0x00FFFFFF;
            }
        }
    /* 最大化按钮（关闭钮左边第二格）：白底 + 单个方框；不可最大化时画灰 */
    for (int y = 0; y < 14 * s; y++)
        for (int x = 0; x < 16 * s; x++) {
            int px = w - 53 * s + x + SHADOW, py = 5 * s + y + SHADOW;
            if (px >= 0 && px < W && py >= 0 && py < H) {
                int edge = (x < s || x >= 15 * s || y < s || y >= 13 * s);
                u32 fg = (chrome & 4) ? 0x00000000 : 0x00AAAAAA;   /* 4=可最大化 */
                buf[py * W + px] = edge ? fg : 0x00FFFFFF;
            }
        }
    /* 最小化按钮（关闭钮左边一格）：白底 + 一条黑色横杠 */
    for (int y = 0; y < 14 * s; y++)
        for (int x = 0; x < 16 * s; x++) {
            int px = w - 37 * s + x + SHADOW, py = 5 * s + y + SHADOW;
            if (px >= 0 && px < W && py >= 0 && py < H) {
                int mid_y = (7 * s <= y && y < 8 * s) && (4 * s <= x && x < 12 * s);
                u32 fg = (chrome & 2) ? 0x00000000 : 0x00AAAAAA;   /* 2=可最小化 */
                buf[py * W + px] = mid_y ? fg : 0x00FFFFFF;
            }
        }
    /* ★ 贴边投影：四边从窗口边缘（0 距离）向外渐变——近深 α=0x50 → 外 α=0
       CRITICAL: 不用 continue（clang -O2 会优化成跳循环尾不递增→死循环/E06——
       之前踩过同款坑）；加 unroll(disable) 防步长展开 */
    #pragma clang loop unroll(disable)
    for (int y = 0; y < H; y++) {
#pragma clang loop unroll(disable)
        for (int x = 0; x < W; x++) {
            int dx, dy;
            /* 三元表达式——clang -O2 陷阱（5706 E06/死循环）——改 if/else */
            if (x < SHADOW) dx = SHADOW - x;
            else if (x >= SHADOW + w) dx = x - (SHADOW + w - 1);
            else dx = 0;
            if (y < SHADOW) dy = SHADOW - y;
            else if (y >= SHADOW + h) dy = y - (SHADOW + h - 1);
            else dy = 0;
            if (dx != 0 || dy != 0) {           /* if 包住——不用 continue */
                int d = dx > dy ? dx : dy;
                if (d > SHADOW) d = SHADOW;
                u32 depth = SHADOW - d + 3;             /* 近窗 depth=16 → 外 depth=1 */
                buf[y * W + x] = 0xFF000000 | depth;    /* 合成标记(高位) + 层数 */

            }
        }
    }
}

/* 普通窗口绘制（最大化用）：缓冲正好 W×H，不画阴影带——
   带阴影的缓冲会被 refreshsub 当"合成层"处理，整屏会变暗。 */
static void draw_win_plain(u32 *buf, int W, int H, const char *title, int s, u32 chrome) {
    fill_rect_c(buf, W, W, H, 0, 0, W, H, 0x00C0C0C0);                 /* 内容区 */
    fill_rect_c(buf, W, W, H, 0, 0, W, 24 * s, 0x00FFFFFF);            /* 标题栏 */
    fill_rect_c(buf, W, W, H, 0, 0, W, 2 * s, 0x00404040);             /* 上边框 */
    fill_rect_c(buf, W, W, H, 0, 0, 2 * s, 24 * s, 0x00404040);        /* 左边框 */
    fill_rect_c(buf, W, W, H, W - 2 * s, 0, 2 * s, 24 * s, 0x00404040);/* 右边框 */
    put_str_cs(buf, W, W, H, 5 * s, 4 * s, title, 0x00000000, s);
    /* 三个按钮：关闭 / 最小化 / 最大化（与 draw_win_shadow 同位置，但无 SHADOW 偏移）*/
    for (int y = 0; y < 14 * s; y++) for (int x = 0; x < 16 * s; x++) {
        int bx = W - 21 * s + x, by = 5 * s + y;
        if (bx >= 0 && bx < W && by >= 0 && by < H)
            buf[by * W + bx] = (closebtn[y / s][x / s] == '@') ? 0x00000000 : 0x00FFFFFF;
        int mx = W - 37 * s + x;
        if (mx >= 0 && mx < W && by >= 0 && by < H)
            buf[by * W + mx] = ((7 * s <= y && y < 8 * s) && (4 * s <= x && x < 12 * s)) ? 0x00000000 : 0x00FFFFFF;
        int zx = W - 53 * s + x;
        if (zx >= 0 && zx < W && by >= 0 && by < H) {
            int edge = (x < s || x >= 15 * s || y < s || y >= 13 * s);
            u32 fg = (chrome & 4) ? 0x00000000 : 0x00AAAAAA;   /* 4=可最大化 */
            buf[by * W + zx] = edge ? fg : 0x00FFFFFF;
        }
    }
}

static volatile u32 g_ta = 0, g_tb = 0, g_tc = 0;
static void task_a(void) {
    for (int i = 0; i < 3; i++) { g_ta++; out_str("[SCHED] A step\n"); sched_yield(); }
    sched_exit();
}
static void task_c(void) {          /* 无限循环任务：用来验证 sched_kill */
    for (;;) { g_tc++; out_str("[SCHED] C step\n"); sched_yield(); }
}

static void task_b(void) {
    for (int i = 0; i < 3; i++) { g_tb++; out_str("[SCHED] B step\n"); sched_yield(); }
    sched_exit();
}

extern "C" volatile u32 user_marker = 0;  /* set by user_main if sysret succeeded */
extern "C" void syscall_entry_asm(void);  /* isr.S */

/* 全局鼠标/窗口状态 — 鼠标处理在 isr2c 中断里（原样复制内核主循环的鼠标分支，
   这样登录界面和用户态下窗口都能拖拽）。这些变量供 isr.h 里的中断处理使用。
   g_shtctl   = 图层管理器指针（窗口/光标的"世界"）
   g_m        = 鼠标包组装状态（3 字节一包）
   g_mx/g_my  = 光标当前屏幕坐标
   g_cur_sht  = 光标图层
   g_mmx/g_mmy/g_drag_sht = 拖拽状态（按下左键时的记录）
   g_login_sht = 登录窗口（不可关闭——判断用） */
SHTCTL *g_shtctl;
MP g_m; int g_mx, g_my; struct SHEET *g_cur_sht;

/* ── ⑦ 窗口增强：任务栏按钮 + 最小化 ──
   任务栏在 back_buf 底部 40px；每个窗口一个按钮（140x26）。
   最小化 = sheet_updown(sht, -1)（图层隐藏，缓冲保留）；
   还原 = 重新 updown 到 top，再把光标顶回 top。 */
struct WinSlot g_wins[MAX_WINS];
int g_wincnt = 0;
static u32 *g_backfb = 0;
static struct SHEET *g_back_sht = 0;   /* 任务栏条刷新用（只刷底部 40px）*/
static int g_hr2 = 0, g_vr2 = 0;

static void taskbar_paint(u32 *fb, u32 stride, u32 w, u32 h) {
    if (g_wincnt == 0 || !fb) return;
    int ty = (int)h - 40;
    for (int i = 0; i < g_wincnt; i++) {
        int x = 8 + i * 148, ww = 140, hh = 26, y = ty + 7;
        if (!g_wins[i].title) continue;
        u32 bg = g_wins[i].min ? 0x00202020 : 0x004A4A4A;
        fill_rect_c(fb, stride, (int)w, (int)h, x, y, ww, hh, bg);
        put_str_c(fb, stride, (int)w, (int)h, x + 6, y + 6, g_wins[i].title, 0x00FFFFFF);
    }
}

/* 把按钮画进 back_buf（拖窗经过任务栏时 refreshsub 读的是 back_buf）*/
static void taskbar_draw(void) {
    if (!g_backfb) return;
    taskbar_paint(g_backfb, (u32)g_hr2, (u32)g_hr2, (u32)g_vr2);
}

extern "C" void taskbar_click(int x, int y) {
    if (!g_backfb || y < g_vr2 - 40) return;
    for (int i = 0; i < g_wincnt; i++) {
        int bx = 8 + i * 148;
        if (x < bx || x >= bx + 140 || !g_wins[i].title) continue;
        struct SHEET *s = g_wins[i].maxed ? g_wins[i].maxsht : g_wins[i].sht;
        if (!s) return;
        if (g_wins[i].min) {                     /* 还原：重新显示（对象一直在，状态不丢）*/
            g_wins[i].min = 0;
            sheet_updown(s, g_shtctl->top);
            if (g_cur_sht) sheet_updown(g_cur_sht, g_shtctl->top);   /* 光标回最顶 */
        } else {                                 /* 最小化：只隐藏，不销毁 */
            g_wins[i].min = 1;
            sheet_updown(s, -1);
            if (g_drag_sht == s) g_drag_sht = 0;
        }
        taskbar_draw();
        if (g_back_sht) sheet_refresh(g_back_sht, 0, g_vr2 - 40, g_hr2, g_vr2);
        return;
    }
}

/* 标题栏最大化按钮：申请整块工作区缓冲（动态堆）→ 重画 → 占满屏幕
   再次点击还原（释放缓冲、恢复原缓冲与位置） */
/* 把第 i 个槽从最大化还原（释放全屏图层/缓冲，恢复原窗口）*/
static void win_do_restore(int i) {
    if (g_wins[i].maxsht) { sheet_free(g_wins[i].maxsht); g_wins[i].maxsht = 0; }
    if (g_wins[i].maxbuf) { page_free(g_wins[i].maxbuf, g_wins[i].maxbuf_pages); g_wins[i].maxbuf = 0; }
    g_wins[i].maxed = 0;
}

extern "C" void win_maximize(struct SHEET *s) {
    for (int i = 0; i < g_wincnt; i++) {
        if (g_wins[i].sht != s && g_wins[i].maxsht != s) continue;
        if (g_wins[i].sht == g_login_sht) return;      /* 登录窗不支持 */
        if (!(g_wins[i].chrome & 4)) return;            /* 该窗口禁用了最大化 */
        if (g_wins[i].maxed) {                         /* ── 还原 ── */
            win_do_restore(i);
            sheet_updown(g_wins[i].sht, g_shtctl->top - 1);
            if (g_cur_sht) sheet_updown(g_cur_sht, g_shtctl->top);
            shtctl_refresh_all(g_shtctl);
            out_file_str("[KERNEL/GUI] max:restored\n");
            return;
        }
        /* ── 最大化：新建占满工作区的图层，原窗口隐藏 ── */
        int W = g_hr2, H = g_vr2 - 40;
        u32 pages = ((u32)W * (u32)H * 4u + 4095u) >> 12;
        u32 *nb = (u32*)page_alloc(pages);
        if (!nb) { out_file_str("[KERNEL/GUI] max:alloc fail\n"); return; }
        draw_win_plain(nb, W, H, g_wins[i].title, UI_SCALE, g_wins[i].chrome);
        struct SHEET *ms = sheet_alloc(g_shtctl);
        if (!ms) { page_free(nb, pages); out_file_str("[KERNEL/GUI] max:no sheet\n"); return; }
        sheet_setbuf(ms, nb, W, H, COL_INV);
        ms->vx0 = 0; ms->vy0 = 0;
        g_wins[i].maxbuf = nb; g_wins[i].maxbuf_pages = pages;
        g_wins[i].maxsht = ms; g_wins[i].maxed = 1;
        sheet_updown(ms, g_shtctl->top);
        sheet_updown(g_wins[i].sht, -1);
        if (g_cur_sht) sheet_updown(g_cur_sht, g_shtctl->top);
        shtctl_refresh_all(g_shtctl);
        { char mb[72]; ksprintf(mb, "[KERNEL/GUI] max:pages=%d free=%d\n", pages, page_free_pages()); out_file_str(mb); }
        return;
    }
}

/* Windows 行为：拖动最大化窗口 → 取消最大化，并按光标相对位置缩小放到光标下 */
extern "C" void win_restore_for_drag(struct SHEET *s, int mx, int my) {
    for (int i = 0; i < g_wincnt; i++) {
        if (g_wins[i].sht != s && g_wins[i].maxsht != s) continue;
        if (!g_wins[i].maxed) return;
        int fullW = g_hr2;
        win_do_restore(i);
        struct SHEET *w = g_wins[i].sht;
        int ww = g_wins[i].bw;
        int rel = (mx * ww) / (fullW ? fullW : 1);      /* 光标在全屏窗口里的相对水平位置 */
        w->vx0 = mx - rel;
        w->vy0 = my - 10;                              /* 让标题栏落在光标下 */
        if (w->vx0 < -(int)SHADOW) w->vx0 = -(int)SHADOW;
        if (w->vy0 < -(int)SHADOW) w->vy0 = -(int)SHADOW;
        sheet_updown(w, g_shtctl->top - 1);
        if (g_cur_sht) sheet_updown(g_cur_sht, g_shtctl->top);
        shtctl_refresh_all(g_shtctl);
        out_file_str("[KERNEL/GUI] max:drag-restore\n");
        return;
    }
}

/* 这个窗口当前是否处于最大化（isr 里据此禁止拖动：整屏图层每拖一次要刷 200 万像素）*/
extern "C" int win_is_maximized(struct SHEET *s) {
    for (int i = 0; i < g_wincnt; i++)
        if (g_wins[i].sht == s || g_wins[i].maxsht == s) return g_wins[i].maxed;
    return 0;
}

/* 取某图层的 chrome 位（1=关闭 2=最小化 4=最大化）*/
static u32 win_chrome_of(struct SHEET *s) {
    for (int i = 0; i < g_wincnt; i++)
        if (g_wins[i].sht == s || g_wins[i].maxsht == s) return g_wins[i].chrome;
    return 7;
}

/* 按当前 chrome 重画标题栏（SysAPI 改完标志后调用）*/
/* 把 idx 设为唯一的活动窗口：其它窗口取消激活并重画（标题变灰）。
   tick 记录激活时刻，GetActiveWindow 用它挑"最近激活"的那个。 */
/* 重画登录输入框那一块（清残光标 + 画当前内容和光标）。
   只碰输入框区域，不碰整窗——整窗重画在 TCG 下太慢。 */
void login_repaint_edit(void) {
    extern struct SHEET *g_login_sht;
    if (!g_login_sht) return;
    for (int i = 0; i < g_wincnt; i++) {
        if (g_wins[i].sht != g_login_sht) continue;
        fill_rect_c(g_wins[i].buf, LOGIN_W+2*SHADOW, LOGIN_W+2*SHADOW, LOGIN_H+2*SHADOW,
                    LOGIN_BX+SHADOW, LOGIN_BY+SHADOW, LOGIN_BW, LOGIN_BH, 0x00101010);
        char l[40]; int n = 0;
        while (n < 31 && login_buf[n]) { l[n] = login_buf[n]; n++; }
        int show_cur = g_login_active && g_login_focus_edit && (((g_ticks / 50) & 1) == 0);
        if (show_cur) { l[n] = '|'; l[n+1] = 0; } else l[n] = 0;
        if (n > 0 || show_cur)
            put_str_cs(g_wins[i].buf, LOGIN_W+2*SHADOW, LOGIN_W+2*SHADOW, LOGIN_H+2*SHADOW,
                       LOGIN_BX+8+SHADOW, LOGIN_BY+SHADOW+4, l,
                       g_login_active ? 0x00FFFFFF : 0x00808080, UI_SCALE);
        io_cli();
        sheet_refresh(g_login_sht, LOGIN_BX-8+SHADOW, LOGIN_BY-8+SHADOW,
                      LOGIN_BX+LOGIN_BW+8+SHADOW, LOGIN_BY+LOGIN_BH+8+SHADOW);
        io_sti();
        break;
    }
}

/* 设置登录窗口的激活状态：只重画**标题文字那一小块**。
   开销：文字区域 ~144×32 像素，比整窗（107,744）小 20 倍，不会卡。
   不碰阴影（阴影在窗口外围，跟标题栏无关），所以不会叠加。 */
void login_set_active(int on) {
    extern struct SHEET *g_login_sht;
    if (!g_login_sht) return;
    g_login_active = (u32)on;
    if (on == 0) g_login_focus_edit = 0;

    for (int i = 0; i < g_wincnt; i++) {
        if (g_wins[i].sht != g_login_sht) continue;
        u32 *b = g_wins[i].buf;
        int W = LOGIN_W + 2*SHADOW, H = LOGIN_H + 2*SHADOW;
        /* 标题栏上实际画的是 "WinDOS Login"；而 w->title 是 "Login"（任务栏按钮用）。
           两者不一致：按 "Login" 算宽度只清 80px，右边会残留旧文字（实测出现
           "LoginS Login"）。这里用标题栏的真实文字，并清满整条标题栏高度。 */
        const char *t = "WinDOS Login";
        int tw = 0; while (t[tw]) tw++;
        if (tw == 0) break;
        int tx = 5*UI_SCALE + SHADOW, ty = 4*UI_SCALE + SHADOW;
        int tW = tw * 8 * UI_SCALE, tH = 16 * UI_SCALE;
        /* 清掉旧文字（白底重填）*/
        fill_rect_c(b, W, W, H, tx, ty, tW, tH, 0x00FFFFFF);
        /* 按激活状态重画文字：活动=黑，非活动=灰 */
        put_str_cs(b, W, W, H, tx, ty, t,
                   on ? 0x00000000 : 0x00808080, UI_SCALE);
        /* 只刷新文字那块（不含阴影带，所以不会触发阴影合成）*/
        io_cli();
        sheet_refresh(g_login_sht, tx, ty, tx + tW, ty + tH);
        io_sti();
        break;
    }
}

void win_activate(int idx) {
    for (int i = 0; i < g_wincnt; i++) {
        if (i == idx) {
            g_wins[i].active = 1;
            g_wins[i].active_tick = (u32)g_ticks;
        } else if (g_wins[i].active) {
            g_wins[i].active = 0;
            /* 非活动 → 重画成灰标题（不能调 win_redraw：它会 refresh_all 递归）*/
            if (g_wins[i].sht && !g_wins[i].maxed) {
                g_draw_active = 0;
                draw_win_shadow(g_wins[i].buf, g_wins[i].bw - 2 * SHADOW,
                                g_wins[i].bh - 2 * SHADOW, g_wins[i].title,
                                UI_SCALE, g_wins[i].chrome);
                g_draw_active = 1;
            }
        }
    }
}

static void win_redraw(int i) {
    if (i < 0 || i >= g_wincnt || !g_wins[i].sht) return;
    g_draw_active = g_wins[i].active ? 1 : 0;   /* 按该窗口自身状态画标题色 */
    if (g_wins[i].maxed && g_wins[i].maxbuf) {
        draw_win_plain(g_wins[i].maxbuf, g_hr2, g_vr2 - 40, g_wins[i].title, UI_SCALE, g_wins[i].chrome);
    } else {
        draw_win_shadow(g_wins[i].buf, g_wins[i].bw - 2 * SHADOW, g_wins[i].bh - 2 * SHADOW,
                        g_wins[i].title, UI_SCALE, g_wins[i].chrome);
    }
    g_draw_active = 1;                          /* 恢复默认（新建窗口是活动的）*/
    shtctl_refresh_all(g_shtctl);
}

static void win_remove(struct SHEET *s);   /* 前置声明 */

/* 强制销毁窗口（TerminateProcess 用：无视 DisableClose）*/
void win_kill(int i) {
    if (i < 0 || i >= g_wincnt) return;
    struct SHEET *s = g_wins[i].sht, *ms = g_wins[i].maxsht;
    if (ms) { sheet_free(ms); g_wins[i].maxsht = 0; }
    if (g_wins[i].maxbuf) { page_free(g_wins[i].maxbuf, g_wins[i].maxbuf_pages); g_wins[i].maxbuf = 0; }
    win_remove(s);
    if (s) sheet_free(s);
    taskbar_draw();
    shtctl_refresh_all(g_shtctl);
    { char db[64]; ksprintf(db, "[KERNEL/GUI] terminated (forced, chrome=%x)\n", g_wins[i].chrome); out_file_str(db); }
}

static void win_remove(struct SHEET *s);   /* 前置声明（定义在下面）*/

/* 标题栏最小化按钮：隐藏图层（窗口对象/状态保留），任务栏按钮变暗 */
extern "C" void win_minimize(struct SHEET *s) {
    out_file_str("[KERNEL/GUI] min:enter\n");
    for (int i = 0; i < g_wincnt; i++) {
        if (g_wins[i].sht != s && g_wins[i].maxsht != s) continue;
        if (!(g_wins[i].chrome & 2)) return;            /* 该窗口禁用了最小化 */
        if (s->height < 0) { char hb[48]; ksprintf(hb, "[KERNEL/GUI] min:already h=%d\n", s->height); out_file_str(hb); return; }
        g_wins[i].min = 1;
        if (g_drag_sht == s) g_drag_sht = 0;
        out_file_str("[KERNEL/GUI] min:updown\n");
        sheet_updown(s, -1);
        out_file_str("[KERNEL/GUI] min:tbdraw\n");
        taskbar_draw();
        out_file_str("[KERNEL/GUI] min:refresh\n");
        if (g_back_sht) sheet_refresh(g_back_sht, 0, g_vr2 - 40, g_hr2, g_vr2);
        out_file_str("[KERNEL/GUI] min:done\n");
        return;
    }
    out_file_str("[KERNEL/GUI] min:notfound\n");
}

/* 关闭按钮：销毁窗口（删任务栏槽 + 释放图层 + 重绘）*/
extern "C" void win_closed(struct SHEET *s) {
    if (!(win_chrome_of(s) & 1)) { out_file_str("[KERNEL/GUI] close:disabled\n"); return; }
    win_remove(s);
    sheet_free(s);
    taskbar_draw();
    shtctl_refresh_all(g_shtctl);
}

/* 彻底移除一个窗口（登录成功后删掉登录窗口；任务栏也不再有它）*/
static void win_remove(struct SHEET *s) {
    for (int i = 0; i < g_wincnt; i++) {
        if (g_wins[i].sht != s) continue;
        for (int k2 = i; k2 < g_wincnt - 1; k2++) g_wins[k2] = g_wins[k2 + 1];
        g_wincnt--;
        if (g_login_sht == s) g_login_sht = 0;
        return;
    }
}
int g_mmx = -1, g_mmy = -1; struct SHEET *g_drag_sht = 0;
struct SHEET *g_login_sht = 0;

/* 系统调用分发器：用户态程序用 syscall 指令进内核（入口在 isr.S 的
   syscall_entry_asm），CPU 自动把调用号放进 RAX、参数放进 RDI/RSI/...
   这里根据 RAX 分发：
     1 = SYS_WRITE —— 内核把用户字符串打印到串口(COM1)
   其他调用号 → 返回 -1（错误，不静默放过）
   注意：不能用 register-asm 变量读寄存器（编译器会优化掉 if），
   所以用显式 movq 读 RAX/RDI。 */
/* 进程表（定义在这里——头文件里的 static 会给每个 .cpp 一份副本）*/
struct ProcSlot g_procs[PROC_MAX];
pid_t g_next_pid = 1;
handle_t g_user_handle = -1;   /* 当前 Ring3 程序的进程句柄 */
u64 g_sys_num, g_sys_arg0, g_sys_arg1, g_sys_arg2, g_sys_arg3, g_sys_arg4, g_sys_arg5;
extern "C" u8 _bss_end;   /* 用户可访问内存上界（按它推导——见下面 US 位翻转） */
extern volatile int g_in_user;   /* 定义在下方；dispatch 要用 */
extern u32 g_user_pid;
extern volatile u32 g_ticks;   /* PIT 时钟计数（定义在下方；这之前要用） */
/* 用户指针必须在已翻 US=1 的区域里（上限按 _bss_end 推，不写死） */
static u64 api_bad_ptr(const char *who, u64 p) {
    char db[96];
    ksprintf(db, "[KERNEL/API] %s: bad user ptr %lx\n", who, p);
    out_file_str(db);
    return (u64)-1;
}

static int user_ptr_ok(u64 p) {
    u64 be; __asm__ volatile("lea %1, %0" : "=r"(be) : "m"(_bss_end));
    u64 lim = (be + 0x1FFFFF) & ~0x1FFFFFull;
    return (p >= 0x1000 && p < lim);
}

/* 用户程序结束 → 回到内核主循环。
   jump_user 用的是独立栈，user_kill 不能 ret（那条栈上没有返回地址），
   所以直接恢复 rsp + rip 跳回主循环里记下的位置。 */
/* 内核栈顶地址（back_to_kernel 切栈用，启动时填）*/
u64 g_kstack_top = 0;
/* 用户程序结束后的落点：**不回主循环**（栈帧对不上，跳回去必崩），
   而是把内核栈切到 g_kstack 顶，然后进一个「等键盘/鼠标」的简单循环。
   反正用户程序结束后系统也不需要再做别的事——中断照常跑，光标照常动。 */
extern "C" void __attribute__((noreturn)) back_to_kernel(void) {
    u64 top = g_kstack_top;
    /* 切栈后不能再碰任何局部变量——直接进死循环 */
    __asm__ volatile("movq %0, %%rsp; xorq %%rbp, %%rbp" :: "r"(top) : "memory");
    for (;;) {
        __asm__ volatile("sti; hlt; cli" ::: "memory");
    }
    __builtin_unreachable();
}

/* 内核侧实现（定义在文件末尾的 sys/systemcalls.h 里）*/
int k_exit_process(u32 code);
int k_disable(u32 num);

extern "C" u64 syscall_dispatch(void) {
    /* RAX 是调用号（它没被 C 破坏——C 不知道 RAX 有意义，但为稳妥也存了）；
       参数全部从 isr.S 存好的全局读（寄存器早被 C 自己的代码占用了）。 */
    u64 num = g_sys_num;
    u64 a1 = g_sys_arg0, a2 = g_sys_arg1, a3 = g_sys_arg2;
    u64 a4 = g_sys_arg3, a5 = g_sys_arg4, a6 = g_sys_arg5;
    (void)a6;
    if (num == 2) {
        return k_exit_process((u32)a1);
    }
    if (num >= 3 && num <= 5) {
        return k_disable((u32)num);
    }

    /* 6 = TerminateProcess(pid)：当前只有一个"进程"，pid 忽略。
       ⚠️ 现有实现只强制销毁窗口（无视 DisableClose）；真正的进程终止要等调度器。*/
    if (num == 6) {
        return TerminateProcess(a1, (u32)a2);   /* hProcess, code */
    }
    /* 7 = GetCurrentProcess() → 进程**句柄**（表下标；-1 = 无）*/
    if (num == 7) {
        if (g_in_user) return (u64)(long long)g_user_handle;
        pid_t p = sched_current_pid();
        return (u64)(long long)(p ? pid_to_handle(p) : -1);
    }
    /* 18 = GetCurrentProcessID() → 进程 **ID**（PID）*/
    if (num == 18) return (u64)(g_in_user ? g_user_pid : sched_current_pid());
    /* 8 = GetTickCount() → 毫秒（PIT 100Hz，1 tick = 10ms） */
    if (num == 8) return (u64)g_ticks * 10ull;
    /* 9 = Sleep(ms)：开中断停机等时钟推进（Ring3 不许 hlt，内核代劳） */
    if (num == 9) {
        u32 target = (u32)g_ticks + ((u32)a1 + 9) / 10;
        while ((u32)g_ticks < target) __asm__ volatile("sti; hlt; cli");
        return 0;
    }
    /* 10 = GetDesktopResolution(w*, h*) */
    if (num == 10) {
        if (!user_ptr_ok(a1)) return api_bad_ptr("GetDesktopResolution w", a1);
        if (!user_ptr_ok(a2)) return api_bad_ptr("GetDesktopResolution h", a2);
        *(u32 *)a1 = (u32)g_hr2;
        *(u32 *)a2 = (u32)g_vr2;
        return 0;
    }
    /* 11 = DebugPrint(s) → 串口/日志 */
    if (num == 11) {
        if (!user_ptr_ok(a1)) return api_bad_ptr("DebugPrint", a1);
        out_file_str((char *)a1);
        out_file_str("\n");
        return 0;
    }
    /* 12 = FatalError(s) → 用户程序自爆走内核 BSOD（指针先校验） */
    if (num == 12) {
        if (!user_ptr_ok(a1)) return (u64)-1;
        out_file_str("[KERNEL/USER_API] FatalError: ");
        out_file_str((char *)a1);
        out_file_str("\n");
        panic((const char *)a1);
        return 0;
    }
    /* 13 = GetMousePos(x*, y*) → 屏幕坐标（图层坐标，含边框） */
    if (num == 13) {
        if (!user_ptr_ok(a1)) return api_bad_ptr("GetMousePos x", a1);
        if (!user_ptr_ok(a2)) return api_bad_ptr("GetMousePos y", a2);
        *(int *)a1 = g_mx;
        *(int *)a2 = g_my;
        return 0;
    }
    /* 14 = CreateWindow(x, y, w, h, title) → 返回窗口句柄（= g_wins 下标）*/
    if (num == 14) {
        int wx = (int)a1, wy = (int)a2, ww = (int)a3, wh = (int)a4;
        const char *wt = (const char *)a5;
        { char db[112]; ksprintf(db, "[KERNEL/GUI] CreateWindow arg x=%d y=%d w=%d h=%d t=%lx\n",
                                 wx, wy, ww, wh, a5); out_file_str(db); }
        if (ww < 80 || wh < 50 || ww > 1600 || wh > 1000) { out_file_str("[KERNEL/GUI] reject: size\n"); return (u64)-1; }
        if (!user_ptr_ok(a5)) { out_file_str("[KERNEL/GUI] reject: title ptr\n"); return api_bad_ptr("CreateWindow title", a5); }
        if (g_wincnt >= (int)(sizeof(g_wins)/sizeof(g_wins[0]))) { out_file_str("[KERNEL/GUI] reject: slots full\n"); return (u64)-1; }
        int BW = ww + 2 * SHADOW, BH = wh + 2 * SHADOW;
        u32 pages = (u32)((BW * BH * 4 + 4095) / 4096);
        u32 *nb = (u32 *)page_alloc(pages);
        if (!nb) { char db[80]; ksprintf(db, "[KERNEL/GUI] reject: page_alloc %d\n", (int)pages); out_file_str(db); return (u64)-1; }
        struct SHEET *ns = sheet_alloc(g_shtctl);
        if (!ns) { out_file_str("[KERNEL/GUI] reject: sheet_alloc\n"); page_free(nb, pages); return (u64)-1; }
        int i = g_wincnt;
        struct WinSlot *w = &g_wins[i];
        w->sht = ns; w->buf = nb; w->bw = BW; w->bh = BH; w->col_inv = COL_INV;
        w->x = wx; w->y = wy; w->maxed = 0; w->maxsht = 0; w->maxbuf = 0;
        w->buf_pages = pages; w->min = 0; w->chrome = 7;
 w->active = 1; w->active_tick = (u32)g_ticks;   /* 新窗口默认活动 */
 w->owner_pid = g_in_user ? g_user_pid : 0;
        /* 标题拷进 title_store（用户指针随时会失效）*/
        { int k = 0; while (wt[k] && k < 47) { w->title_store[k] = wt[k]; k++; } w->title_store[k] = 0; }
        w->title = w->title_store;
        out_file_str("[KERNEL/GUI] step1 draw_shadow\n");
        draw_win_shadow(nb, ww, wh, w->title, UI_SCALE, w->chrome);
        out_file_str("[KERNEL/GUI] step2 setbuf\n");
        sheet_setbuf(ns, nb, BW, BH, COL_INV);
        out_file_str("[KERNEL/GUI] step3 slide\n");
        sheet_slide(ns, wx, wy);
        out_file_str("[KERNEL/GUI] step4 updown\n");
        sheet_updown(ns, g_shtctl->top);
        out_file_str("[KERNEL/GUI] step5 shadowreg\n");
        g_shadow_shts[g_shadow_cnt++] = ns;
        g_wincnt++;
        out_file_str("[KERNEL/GUI] step6 taskbar\n");
        taskbar_draw();
        out_file_str("[KERNEL/GUI] step7 refresh_all\n");
        shtctl_refresh_all(g_shtctl);
        out_file_str("[KERNEL/GUI] step8 done\n");
        { char db[80]; ksprintf(db, "[KERNEL/GUI] CreateWindow h=%d %dx%d owner=%d\n", i, ww, wh, (int)w->owner_pid); out_file_str(db); }
        return (u64)i;
    }
    /* 15 = DestroyWindow(h)：只能销毁自己名下的窗口 */
    if (num == 15) {
        int h = (int)a1;
        if (h < 0 || h >= g_wincnt) return (u64)-1;
        u32 me = g_in_user ? g_user_pid : 0;
        if (g_wins[h].owner_pid != 0 && g_wins[h].owner_pid != me) return (u64)-1;  /* 不是你的 */
        win_kill(h);
        return 0;
    }
    /* 16 = RenameWindow(h, name) */
    if (num == 16) {
        int h = (int)a1;
        if (h < 0 || h >= g_wincnt) return (u64)-1;
        if (!user_ptr_ok(a2)) return api_bad_ptr("RenameWindow name", a2);
        u32 me = g_in_user ? g_user_pid : 0;
        if (g_wins[h].owner_pid != 0 && g_wins[h].owner_pid != me) return (u64)-1;
        const char *nn = (const char *)a2;
        int k = 0; while (nn[k] && k < 47) { g_wins[h].title_store[k] = nn[k]; k++; }
        g_wins[h].title_store[k] = 0;
        g_wins[h].title = g_wins[h].title_store;
        { char db[96]; ksprintf(db, "[KERNEL/GUI] rename h=%d -> '%s'\n", h, g_wins[h].title); out_file_str(db); }
        /* 顺序：先改任务栏按钮（写 back_buf），再让 win_redraw 一次刷屏——
           否则 refresh_all 之后改 back_buf，任务栏那段不会上屏 */
        taskbar_draw();
        win_redraw(h);        /* 重画标题+边框+阴影，内部含 shtctl_refresh_all */
        return 0;
    }
    /* 17 = GetActiveWindow() → 本进程**最近激活**的窗口句柄（B 语义）
       没有窗口返回 -1。注意：这是窗口句柄（HWND 那套），不是进程句柄。 */
    if (num == 17) {
        u32 me = g_in_user ? g_user_pid : 0;
        int best = -1; u32 best_tick = 0;
        for (int i = 0; i < g_wincnt; i++) {
            if (!g_wins[i].sht || g_wins[i].owner_pid != me) continue;
            if (best < 0 || g_wins[i].active_tick >= best_tick) {
                best = i; best_tick = g_wins[i].active_tick;
            }
        }
        return (u64)(long long)best;
    }
    /* 未实现 API：调用号 0xFFFFFFFF（NaN）→ 直接返回 -1，不区分是谁 */
    if (num == 0xFFFFFFFFu) return (u64)-1;
    if (num == 1) {
        /* 用户可访问区 = 已翻 US=1 的低内存（与上面 US 位翻转同一来源）。
           不能写死 8MB：.bss 涨到 10.6MB 后用户字符串/栈都在 8MB 以上，
           写死上限会把合法指针全判成越界。按 _bss_end 向上取整到 2MB 页。 */
        u64 be; __asm__ volatile("lea %1, %0" : "=r"(be) : "m"(_bss_end));
        u64 lim = (be + 0x1FFFFF) & ~0x1FFFFFull;
        if ((u64)a1 < 0x1000 || (u64)a1 >= lim) {out_file_str("[KERNEL/USER_API/EXCPTION]\
                             Application used Pointer DIDN'T in user mem area/");return -1;  /* 指针必须在用户区 */}
        out_file_str((char*)a1);
        return 0;
    }
    return (u64)-1;          /* unknown syscall → error (no silent pass-through) */
}
unsigned char keystatus[256];
volatile u32 g_ticks;
static int g_exfat_on_nvme = 0;
u64 g_user_kern_rsp = 0;      /* 进用户态前保存的内核栈 */
u64 g_syscall_user_rsp = 0;   /* syscall 入口临时存用户栈（isr.S 用） */
/* syscall 参数（isr.S 里在 call 之前存进来——C 函数不能直接读寄存器） */
/* 内核栈（TSS.RSP0 指向它，也是 back_to_kernel 恢复的目标）——提到文件作用域，
   因为 back_to_kernel 要用它 */
static u8 g_kstack[16384] __attribute__((aligned(16)));
/* back_to_kernel 的目标：用户程序结束后跳回主循环（rsp + 标签地址） */
u64 g_back_rsp = 0, g_back_rip = 0;
u64 g_mainloop_rsp = 0;       /* 主循环入口的 rsp（用户程序返回时恢复到这里） */
/* 崩溃黑匣子用的盘位——exfat_init 成功后填（黑匣子不自己探测，避免在坏状态下摸盘） */
int g_crash_ch = 0, g_crash_dv = 0;
u32 g_crash_part_lba = 0;
volatile int g_in_user = 0;   /* 当前是否在 Ring3 */
volatile int g_kill_user = 0; /* 请求终止用户程序 */
u32 g_user_pid = 0;           /* Ring3 程序的 pid（jump_user 里分配）*/   /* NVMe 上挂上 exFAT 后置 1：禁用裸扇区日志/自测 */

// 键盘扫描码 → 字符表（原版 WinDOS 的）：
//   keytable0 = 普通键（无 Shift）  keytable1 = Shift 组合键
//   索引 = 扫描码（Set1 键盘），值是字符或 0（无对应字符）
//   '0x08'=退格  '0x0a'=回车
static char keytable0[0x80] = {
    0,   0,   '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '^', 0x08, 0,
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '@', '[', 0x0a, 0, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ';', ':', 0,   0,   ']', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', ',', '.', '/', 0,   '*', 0,   ' ', 0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0x5c, 0,  0,   0,   0,   0,   0,   0,   0,   0,   0x5c, 0,  0
};
static char keytable1[0x80] = {
    0,   0,   '!', 0x22, '#', '$', '%', '&', 0x27, '(', ')', '~', '=', '~', 0x08, 0,
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '`', '{', 0x0a, 0, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', '+', '*', 0,   0,   '}', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0,   '*', 0,   ' ', 0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', '.', 0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   '_', 0,   0,   0,   0,   0,   0,   0,   0,   0,   '|', 0,   0
};

constexpr int MAX_INT = 2147483647;
extern "C" void user_main(void);

extern "C" u8 _bss_start, _bss_end;
u64 KERN_BASE = 0;

/* ============================================================
 * _start —— 内核入口（bootloader 跳进来，传 BootInfo*：framebuffer 信息）
 * 顺序：关中断 → 记 CR0/CR3 → 清 BSS → 装自己的 GDT → 改页表 US 位
 *       → 设 syscall 入口(LSTAR) → 初始化显示 → 建图层/窗口/登录界面
 *       → 进主循环（等键盘输入登录）
 * ============================================================ */
extern "C" __attribute__((section(".text.start"))) void _start(BootInfo *info) {
    /* CRITICAL: disable interrupts IMMEDIATELY — between gdt_init() and
       lidt_idt() the firmware timer IRQ can fire and jump through the
       FIRMWARE IDT with OUR GDT loaded → random #GP/#PF crash at a
       different spot every boot! */
    __asm__ volatile("cli");
    {
        /* UMIP（防 Ring3 用 SIDT 拿 IDT 地址——CIH 提权手法）。
           ★ 必须先查 CPUID：QEMU 默认 CPU 不支持 UMIP——
           直接写 CR4 置位会 #GP（启动即崩——踩过！） */
        u32 umip_ok = 0;
        __asm__ volatile(
            "movl $7, %%eax; xorl %%ecx, %%ecx; cpuid;"
            "shrl $3, %%ecx; andl $1, %%ecx"
            : "=c"(umip_ok) : : "eax", "ebx", "edx");
        if (umip_ok) {
            u64 cr4v;
            __asm__ volatile("movq %%cr4, %0" : "=r"(cr4v));
            cr4v |= 0x800;   /* bit11 = UMIP */
            __asm__ volatile("movq %0, %%cr4" :: "r"(cr4v) : "memory");
        }
    }//防止Ring3--提权-->Ring0（仅当 CPU 支持 UMIP）
    { u64 cr0, cr3, cr4;
      __asm__ volatile("movq %%cr0, %0" : "=r"(cr0));
      __asm__ volatile("movq %%cr3, %0" : "=r"(cr3));
      __asm__ volatile("movq %%cr4, %0" : "=r"(cr4));
      char dbg[64]; ksprintf(dbg,"[KERNEL/INFO] CR0=%x CR3=%x CR4=%x",(u32)cr0,(u32)cr3,(u32)cr4); out_file_str(dbg); }
    /* 引导盘位置（引导器经 UEFI DevicePath 拿到的——不是猜的）：
       kind: 1=ATA/IDE 2=SATA(AHCI) 3=NVMe 4=USB / pci = bus<<16|dev<<8|func */
    /* 裁剪基元自检（哨兵法）：界外绘制不许碰到哨兵，界内绘制必须画上 */
    { int st1 = draw_selftest(); char dbg[64];
      ksprintf(dbg, "[KERNEL/INFO] [DRAW] selftest %s (r=%d)", st1 == 0 ? "PASS" : "FAIL", st1);
      out_file_str(dbg); out_file_str("\n"); }
    /* ── 动态堆：把引导器从 UEFI 要来的 64MB 交给页分配器 ── */
    { int pr = page_init(info->heap_base, info->heap_size);
      char dbg[112];
      ksprintf(dbg, "[KERNEL/INFO] [MEM] heap=%lx size=%lxB init=%d pages=%d\n",
               info->heap_base, info->heap_size, pr, page_total_pages());
      out_file_str(dbg); }
    /* 页分配器自检：分配/4KB对齐/连续/写满/释放回收 */
    { int st2 = page_selftest(); char dbg[80];
      ksprintf(dbg, "[KERNEL/INFO] [MEM] page allocator %s (r=%d) pool=%d pages",
               st2 == 0 ? "PASS" : "FAIL", st2, page_free_pages());
      out_file_str(dbg); out_file_str("\n"); }
    /* ── 调度器自检（协作式轮转）：A/B 交替各跑 3 步 ── */
    {
        sched_init();
        /* T1: 默认 4 页 */
        { u32 p1 = sched_create(task_a, "A");
          char db[72]; ksprintf(db, "[SCHED/T] default4 pid=%d\n", (int)p1); out_file_str(db); }
        /* T2: 显式 64 页；T3: 0 页应失败 */
        { u32 p2 = sched_create_ex(task_b, "B", 8);
          char db[72]; ksprintf(db, "[SCHED/T] pages8 pid=%d\n", (int)p2); out_file_str(db); }
        { u32 p3 = sched_create_ex(task_b, "B-bad", 0);
          char db[72]; ksprintf(db, "[SCHED/T] zero pid=%x (expect FFFFFFFF)\n", (u32)p3); out_file_str(db); }
        int guard = 0;
        while (sched_alive() > 0 && guard++ < 1000) sched_yield();
        char db[112];
        ksprintf(db, "[SCHED] done A=%d B=%d alive=%d guard=%d\n", g_ta, g_tb, sched_alive(), guard);
        out_file_str(db);

        /* kill 测试：C 是死循环任务，跑 5 轮后杀掉，之后不应再涨 */
        u32 pc = sched_create(task_c, "C");
        for (int i = 0; i < 5; i++) sched_yield();
        u32 c_before = g_tc;
        int kr = sched_kill(pc);
        for (int i = 0; i < 5; i++) sched_yield();
        ksprintf(db, "[SCHED] kill pid=%d r=%d C_before=%d C_after=%d alive=%d\n",
                 (int)pc, kr, (u32)c_before, (u32)g_tc, sched_alive());
        out_file_str(db);
    }
    { char dbg[112]; ksprintf(dbg,"[KERNEL/INFO] bootdev kind=%d pci=%x part_lba=%x part_sz=%x ch=%d dv=%d",
        info->ctrl_kind, info->pci_addr, info->part_lba, info->part_size, info->ata_ch, info->ata_dv); out_file_str(dbg); }
    /* ── ATA 真盘读取自检：用 UEFI 给的位置直接读分区引导扇区，
       看状态位与签名（"EXFAT"/"FAT16/32" + 0xAA55）——证明 PIO 真能读写 ── */
    {
        static u8 sec0[512];
        u16 base = info->ata_ch ? 0x170 : 0x1F0;
        u8 st0 = in8(base + 7);
        int rr = ide_read_sector((int)info->ata_ch, (int)info->ata_dv, info->part_lba, 1, sec0);
        u8 st1 = in8(base + 7);
        char dbg[160];
        ksprintf(dbg, "[KERNEL/INFO] ATAread ch=%d dv=%d lba=%x st=%x->%x ret=%d oem=%x%x%x%x%x%x%x%x aa55=%x%x",
            (int)info->ata_ch, (int)info->ata_dv, info->part_lba, st0, st1, rr,
            sec0[3],sec0[4],sec0[5],sec0[6],sec0[7],sec0[8],sec0[9],sec0[10], sec0[510], sec0[511]);
        out_file_str(dbg);
        /* ── 日志盘：按【内容签名】识别，不看盘位顺序（换个机器换根线照样能找到）── */
        static u8 sig[512], wbuf[512], rbuf[512];
        int lch = -1, ldv = -1;
        for (int ch = 0; ch <= 1 && lch < 0; ch++)
            for (int dv = 0; dv <= 1 && lch < 0; dv++) {
                if (ch == (int)info->ata_ch && dv == (int)info->ata_dv) continue;   /* 跳过引导盘 */
                if (ide_read_sector(ch, dv, 0, 1, sig) != 0) continue;
                if (sig[0]=='W'&&sig[1]=='I'&&sig[2]=='N'&&sig[3]=='D'&&sig[4]=='B'&&sig[5]=='G'&&sig[6]=='0'&&sig[7]=='1')
                    { lch = ch; ldv = dv; }
            }
        if (lch >= 0) {
            for (int i = 0; i < 512; i++) wbuf[i] = 0;
            wbuf[0]=0xAA; wbuf[1]=0x55; wbuf[2]='L'; wbuf[3]='O'; wbuf[4]='G';
            int wr = ide_write_sector(lch, ldv, 1, 1, wbuf);
            int r2 = ide_read_sector(lch, ldv, 1, 1, rbuf);
            int ok = (r2 == 0 && rbuf[0]==0xAA && rbuf[1]==0x55 && rbuf[2]=='L' && rbuf[3]=='O' && rbuf[4]=='G');
            ksprintf(dbg, "[KERNEL/INFO] logdisk ch=%d dv=%d wr=%d rd=%d %s",
                     lch, ldv, wr, r2, ok ? "WRITE_OK" : "WRITE_FAIL");
            out_file_str(dbg);
        } else {
            out_file_str("[KERNEL/INFO] logdisk: no WINDBG01 signature on any drive");
        }
        /* ── ATA 端口自检：写 LBA 寄存器再读回 + IDENTIFY 状态采样 + PCI 配置 ── */
        {
            u32 cmdi = pci_read(0,1,1,0x04), clsi = pci_read(0,1,1,0x08);
            u32 pb0 = pci_read(0,1,1,0x10), pb1 = pci_read(0,1,1,0x14);
            u32 pb2 = pci_read(0,1,1,0x18), pb3 = pci_read(0,1,1,0x1C);
            ksprintf(dbg, "[KERNEL/INFO] ide pci cmd=%x cls=%x progif=%x bar=%x,%x,%x,%x",
                     cmdi, clsi, (clsi >> 8) & 0xFF, pb0, pb1, pb2, pb3);
            out_file_str(dbg);
            u8 r1, r2;
            out8(0x173, 0x5A); r1 = in8(0x173);
            out8(0x173, 0xA5); r2 = in8(0x173);
            ksprintf(dbg, "[KERNEL/INFO] ata port chk lba_lo reg: 5A->%x  A5->%x  st=%x alt=%x",
                     r1, r2, in8(0x177), in8(0x376));
            out_file_str(dbg);
            /* IDENTIFY(0xEC) 到二级主盘：选盘 → 采样状态 */
            out8(0x176, 0xA0); for (int i = 0; i < 4; i++) in8(0x177);
            out8(0x172, 0); out8(0x173, 0); out8(0x174, 0); out8(0x175, 0);
            out8(0x177, 0xEC);
            ksprintf(dbg, "[KERNEL/INFO] ata ident st: %x %x %x %x err=%x",
                     in8(0x177), in8(0x177), in8(0x177), in8(0x177), in8(0x171));
            out_file_str(dbg);
        }
    }
    /* KERN_BASE = runtime address of _start — compute into LOCAL first!
       (KERN_BASE itself lives in BSS — the zeroing loop below would wipe it!) */
    u64 kb;
    __asm__ volatile("lea _start(%%rip), %0" : "=r"(kb));
    /* 清零 BSS 段（未初始化全局变量区）——bootloader 只拷贝了 text+data，
       BSS 必须手动清零（C 全局变量初始值=0 靠这个）。用 RIP-relative lea 取地址 */
    {
        u64 bs, be;
        __asm__ volatile("lea %1, %0" : "=r"(bs) : "m"(_bss_start));
        __asm__ volatile("lea %1, %0" : "=r"(be) : "m"(_bss_end));
        for(u8 *p=(u8*)bs; p<(u8*)be; p++) *p=0;
    }
    KERN_BASE = kb;  /* AFTER zeroing */
    { char dbg[48];
        ksprintf(dbg,"[KERNEL/INFO] KB=%x",(u32)kb);
        out_file_str(dbg);
    }
    { char dbg[64]; ksprintf(dbg,"[KERNEL/INFO] build: %s", build_date); out_file_str(dbg); }
    { u64 bs2, be2;
        __asm__ volatile("lea %1, %0" : "=r"(bs2) : "m"(_bss_start));
        __asm__ volatile("lea %1, %0" : "=r"(be2) : "m"(_bss_end));
        char dbg[64];
        ksprintf(dbg,"[KERNEL/INFO] bss %x-%x sz=%x",(u32)bs2,(u32)be2,(u32)(be2-bs2)); LOG_INFO(dbg); }
    gdt_init();  // own GDT + TSS descriptor (was missing!)
    /* 关键：UEFI 的页表把低 4MB 标成"仅内核可访问"(US=0)——用户态(Ring3)
       一访问就 #PF。这里把 PML4E/PDPE/PDE 的 US 位(bit2)全置 1，
       让用户态能用低内存（用户栈/用户代码都在这里）。
       权限是四级页表 AND 出来的：任何一级 US=0 都不行，所以全改。 */
    {   u64 cr3v; __asm__ volatile("movq %%cr3, %0" : "=r"(cr3v));
        u64 *pml4t = (u64*)cr3v;
        u64 *pdptt = (u64*)(pml4t[0] & 0xFFFFF000);
        u64 *pdt = (u64*)(pdptt[0] & 0xFFFFF000);
        /* UEFI marks page-table pages read-only; CR0.WP=1 makes Ring0 writes
         to them #PF. Clear WP around the edits, then restore. */
        u64 cr0v; __asm__ volatile("movq %%cr0, %0" : "=r"(cr0v));
        __asm__ volatile("movq %0, %%cr0" :: "r"(cr0v & ~0x10000ULL) : "memory");
        { char dbg[64]; ksprintf(dbg,"[KERNEL/INFO] PTE %x %x %x",(u32)pml4t[0],(u32)pdptt[0],(u32)pdt[0]); out_file_str(dbg); }
        /* permission is ANDed across ALL levels: PML4E/PDPE were US=0 (0x23)! */
        pml4t[0] |= 0x4;  /* PML4E US=1 */
        pdptt[0] |= 0x4;  /* PDPTE US=1 */
        /* US 必须覆盖内核镜像 + .bss 占用的每一个 2MB 页：
           用户栈就在 .bss 里（jump_user 的 static 数组），写死 0..8MB
           的列表一旦有缓冲变大就失效——back_buf 涨到 1920x1080 后
           .bss 到 ~10.4MB、user_stack 落在 10.8MB，Ring3 第一条 push
           就 #PF（errcode 7 = P|W|U）。改成按 _bss_end 推导。 */
        u64 be_rt;
        __asm__ volatile("lea %1, %0" : "=r"(be_rt) : "m"(_bss_end));
        for (u64 i = 0; i <= (be_rt >> 21); i++)
            if (pdt[i] & 1) pdt[i] |= 0x4;   /* 只翻已存在的 PDE */
        __asm__ volatile("movq %0, %%cr0" :: "r"(cr0v) : "memory");
        /* flush TLB — stale US=0 entries would still #PF from Ring3!
         mov cr3 + invlpg for the low 4MB (QEMU big-page TLB is sticky) */
        __asm__ volatile("movq %0, %%cr3" :: "r"(cr3v) : "memory");
        for (u64 va = 0; va < 0x400000; va += 0x1000)
            __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
        LOG_INFO("US bits set");
    }
    /* ── 映射 NVMe BAR0 (0x800000000 = 32GB) 为 2MB 大页 ──
      US=0：NVMe 寄存器只能内核访问（用户态写 CC.EN 能关盘 / DMA 读内核内存）*/
    {
        static u64 nvme_pdt[512] __attribute__((aligned(4096)));   /* 新 PDT 页（4KB 对齐）*/
        for (int i = 0; i < 512; i++) nvme_pdt[i] = 0;

        u64 cr3v; __asm__ volatile("movq %%cr3, %0" : "=r"(cr3v));
        u64 *pml4t = (u64*)cr3v;
        u64 *pdptt = (u64*)(pml4t[0] & 0xFFFFF000);

        u64 cr0v; __asm__ volatile("movq %%cr0, %0" : "=r"(cr0v));
        __asm__ volatile("movq %0, %%cr0" :: "r"(cr0v & ~0x10000ULL) : "memory");

        pdptt[32]   = ((u64)nvme_pdt) | 0x03;       /* PDPTE→新 PDT（P|RW，US=0）*/
        nvme_pdt[0] = 0x800000000ULL  | 0x83;       /* 2MB 大页 @32GB（P|RW|PS，US=0）*/

        __asm__ volatile("movq %0, %%cr0" :: "r"(cr0v) : "memory");
        __asm__ volatile("movq %0, %%cr3" :: "r"(cr3v) : "memory");   /* 刷 TLB */
        out_file_str("[KERNEL/NVMe] BAR0 mapped");
    }
    /* 设 LSTAR MSR（0xC0000082）= syscall 指令的入口——
       用户态执行 syscall 时 CPU 自动跳到这里（进内核） */
    {   u64 sce; __asm__ volatile("lea %1, %0" : "=r"(sce) : "m"(syscall_entry_asm));
        __asm__ volatile("movl $0xC0000082, %%ecx; movl %0, %%eax; movl %1, %%edx; wrmsr"
                         :: "r"((u32)sce), "r"((u32)(sce >> 32))
                         : "eax", "ecx", "edx", "memory");
        LOG_INFO("LSTAR set");
    }
    LOG_INFO("STARTUP gdt");
    u32 *fb = (u32*)info->fb_base;
    u32 hr=info->hr, vr=info->vr, st=info->stride;
    disp_init(fb, hr, vr, st);
    LOG_INFO("STARTUP disp");
    LOG_INFO("STARTUP pre");
    u128 range = 0;
    pid_t pid = pid_alloc();
    LOG_INFO("STARTUP pid");
    /* 图层管理器(shtctl)初始化：
       lm_map = 屏幕映射数组（每像素记"属于哪个图层"，供刷新用）
       shtctl = 图层管理器：管理所有图层（背景/窗口/光标）的叠放和刷新
       声明顺序重要：lm_map 在前、shtctl 在后，BSS 里不重叠 */
    /* 屏幕映射数组：从动态堆分配（原来是 .bss 里 2MB 静态数组）*/
    u8 *lm_map = (u8*)page_alloc((hr * vr + 4095u) >> 12);
    if (!lm_map) { LOG_CRITICAL("lm_map alloc fail"); for(;;) __asm__ volatile("hlt"); }
    static SHTCTL shtctl; shtctl_init(&shtctl, fb, hr, vr, lm_map);
    { char mb[64]; ksprintf(mb, "[KERNEL/MEM] lm_map=%x free=%d\n", (u32)(u64)lm_map, page_free_pages()); out_file_str(mb); }
    LOG_INFO("STARTUP lmi");
    { char dbg[48]; ksprintf(dbg,"[KERNEL/INFO] fb=%x hr=%d vr=%d st=%d",(u32)(u64)fb,hr,vr,st); LOG_INFO(dbg); }

            /* 画桌面背景（直接写 framebuffer）：青绿色(0x008080)，
               底部 40px 是黑色任务栏 */
    for(u32 y=0;y<vr;y++){u32 c=(y>=vr-40)?0:0x00008080;
        for(u32 x=0;x<hr;x++)fb[y*st+x]=c;}
        LOG_INFO("STARTUP drawn");
        LOG_INFO("STARTUP desktop");
            put_str_c(fb,st,(int)hr,(int)vr,8,8,"WinDOS UEFI Kernel",0x00FFFFFF);
        put_str_c(fb,st,(int)hr,(int)vr,8,28,"Mouse: OK  Key: OK",0x00FFFFFF);
        LOG_INFO("STARTUP text");
            
    // ── 创建 "WinDOS" 演示窗口（带渐变阴影——合成：下层−depth×step）──
    #define ENABLE_DEMO_WINDOW 0   /* 1 = 建内核演示窗口（假应用窗口）；0 = 只有应用自己的窗口 */
    static u32 win_buf[(200*UI_SCALE+2*SHADOW)*(120*UI_SCALE+2*SHADOW)];
    draw_win_shadow(win_buf, 200*UI_SCALE, 120*UI_SCALE, "WinDOS", UI_SCALE, 7);
    LOG_INFO("STARTUP drawn");
    /* 背景图层（sht_back）——独立缓冲 back_buf（原版做法）：
       背景是最底图层（sid=0，map 里 0 就代表"桌面"）
       必须用独立内存缓冲而不是直接用 fb 本身（直接自拷贝慢）
       back_buf 内容 = 桌面青绿 + 底部任务栏黑色（和上面画的桌面一致，
       否则拖窗口经过任务栏会把任务栏擦掉） */
    /* 按最大模式(1920x1080)开——下面填充循环和 sheet_setbuf 都用 hr/vr，
       800x600 的数组按 1280x800 用会越界写 ~2.1MB，正好糊掉
       cur_buf / kstack / login_wbuf / g_fb / tss / user_stack */
    /* 背景缓冲：从动态堆分配（原来是 .bss 里 8.3MB 静态数组）*/
    /* 按**实际**分辨率分配（不写死 1920×1080）——写死会在别的模式下越界或不够 */
    u32 *back_buf = (u32*)page_alloc((hr * vr * 4u + 4095u) >> 12);
    if (!back_buf) { LOG_CRITICAL("back_buf alloc fail"); for(;;) __asm__ volatile("hlt"); }
    { char mb[64]; ksprintf(mb, "[KERNEL/MEM] back_buf=%x free=%d\n", (u32)(u64)back_buf, page_free_pages()); out_file_str(mb); }
    /* background + taskbar (bottom 40px black) — must MATCH the desktop
       drawn by shtctl_refresh_all, or dragging a window over the taskbar
       erases it (back sheet repaints its buffer over it) */
    for (u32 y = 0; y < vr; y++) {
        u32 bg = (y >= vr-40) ? 0 : 0x00008080;
        for (u32 x = 0; x < hr; x++) back_buf[y*hr+x] = bg;
    }
    struct SHEET *sht_back = sheet_alloc(&shtctl);
    sheet_setbuf(sht_back, back_buf, hr, vr, (u32)-1);
    sht_back->vx0 = 0; sht_back->vy0 = 0;
    sheet_updown(sht_back, 0);
    struct SHEET *win_sht = 0;
    if (ENABLE_DEMO_WINDOW) win_sht = sheet_alloc(&shtctl);
    if (win_sht) {
    sheet_setbuf(win_sht, win_buf, 200*UI_SCALE + 2 * SHADOW, 120*UI_SCALE + 2 * SHADOW, COL_INV);
    win_sht->vx0 = 80 - SHADOW; win_sht->vy0 = 72 - SHADOW;
    LOG_INFO("STARTUP wadd");
    sheet_updown(win_sht, 1);
    g_shadow_shts[g_shadow_cnt++] = win_sht;   /* ★ 注册阴影窗口——刷新联动 */
    }
    LOG_INFO("STARTUP win");

    // ── 创建鼠标光标图层（源图 18x16 箭头 × UI_SCALE）──
    // cur_buf 先全填透明色(0x00FF00FF)，再把 cs 字符画写进去
    // （b=黑色 o=白色，/ 保持透明）；每个源像素铺成 UI_SCALE×UI_SCALE 块
    static u8 cur_buf[CUR_W * CUR_H * 4];
    for(int i=0;i<CUR_W*CUR_H*4;i++){cur_buf[i]=0xFF;((u32*)cur_buf)[i/4]=0x00FF00FF;}
    for(u32 dy=0;dy<16;dy++)for(u32 dx=0;dx<18;dx++){
        u8 p=cs[dy][dx];
        if(p!='/'){   /* 不用 continue——本项目被 clang -O2 + continue 坑过 */
            u32 col=(p=='b')?0x00000000:0x00FFFFFF;   /* 黑/白都高位 0x00——0xFF 高位会与阴影半透明标记冲突 */
            for(u32 sy=0;sy<UI_SCALE;sy++)for(u32 sx=0;sx<UI_SCALE;sx++)
                ((u32*)cur_buf)[(dy*UI_SCALE+sy)*CUR_W + (dx*UI_SCALE+sx)]=col;
        }
    }
    struct SHEET *cur_sht = sheet_alloc(&shtctl);
    sheet_setbuf(cur_sht, (u32*)cur_buf, CUR_W, CUR_H, COL_INV);
    LOG_INFO("STARTUP cursor");
    
    int mx=hr/2, my=vr/2;
    cur_sht->vx0=mx; cur_sht->vy0=my;
    sheet_updown(cur_sht, 2);
    g_shtctl = &shtctl; g_cur_sht = cur_sht; g_mx = mx; g_my = my;
    /* ── 中断系统初始化 ──
       默认所有中断向量 → isr_default；异常 0-31 → 死屏(BSOD)
       0x20=PIT 时钟  0x21=键盘  0x2c=鼠标
       然后 PIC 初始化、PIT 定时器、键盘/鼠标驱动、开中断(sti) */
    /* ★ 内核栈(TSS.RSP0)：中断/系统调用切换的栈——必须在开中断(sti)前设置，
       否则中断触发→CPU 切到未设置的 RSP0(垃圾栈)→中断处理卡死(freeze) */
    u64 ksp;
    __asm__ volatile("lea %1, %0" : "=r"(ksp) : "m"(g_kstack[0]));
    tss_set_rsp0(ksp + sizeof(g_kstack));
    g_kstack_top = ksp + sizeof(g_kstack);

    for(int i=0;i<256;i++)set_gate(i,(void*)isr_default);
    exc_init();   // 异常 0-31 → 蓝屏
    set_gate(0x20,(void*)isr20);
    set_gate(0x21,(void*)isr21);
    set_gate(0x2c,(void*)isr2c);
    { u64 g = ((u64)idt[0x20].hi<<32)|((u64)idt[0x20].mid<<16)|idt[0x20].lo; char dbg[48]; ksprintf(dbg,"[int] gate20=%x",(u32)g); LOG_INFO(dbg); }
    lidt_idt(); LOG_INFO("[int] lidt"); pic_init(); LOG_INFO("[int] pic"); pit_init(); LOG_INFO("[int] pit"); init_keyboard(); LOG_INFO("[int] kbd"); mouse_enable(); LOG_INFO("[int] mouse"); __asm__ volatile("sti"); LOG_INFO("[int] sti");
    LOG_INFO("STARTUP idt");
    
    /* 桌面刷新 + 登录窗口创建期间保持中断关闭：鼠标中断 isr2c 也在动图层表
       （sheet_free/shtctl_refresh_all/sheet_updown），这些操作不可重入——
       鼠标包正好落在刷新中间会踩坏图层表（野指针写 → #PF）。
       IF 由主循环的 io_stihlt() 恢复。 */
    io_cli();
    LOG_INFO("[login]11 refresh");
    shtctl_refresh_all(&shtctl);
    LOG_INFO("STARTUP refresh");
    MP m={};int errors=0;
    int key_shift=0, key_leds=0, bsod_triggered=0;
    struct SHEET *sht=nullptr; int mmx=-1, mmy=-1; int x,y;
    // ── 登录窗口（Ring 0 界面，不可关闭——保证系统入口永远存在）──
    // login_buf = 用户名输入缓冲（最长 32）
    // login_wbuf = 登录窗口的像素缓冲（400x200）
    // 输入 "sysdebug" 按回车 → Ring 1；其他名字 → Ring 3
    LOG_INFO("[login]1 buf");
    int logged_in = 0;
    LOG_INFO("[login]2 wbuf");
    static u32 login_wbuf[(LOGIN_W+2*SHADOW)*(LOGIN_H+2*SHADOW)];   /* ★ 带阴影（加大缓冲） */
    LOG_INFO("[login]3 draw_shadow");
    draw_win_shadow(login_wbuf, LOGIN_W, LOGIN_H, "WinDOS Login", UI_SCALE, 2);   /* 登录窗不可最大化 → 图标灰 */
    LOG_INFO("[login]4 put_str");
    put_str_cs(login_wbuf, LOGIN_W+2*SHADOW, LOGIN_W+2*SHADOW, LOGIN_H+2*SHADOW, 24+SHADOW, LOGIN_BY+SHADOW+4, "Username:", 0x00000000, UI_SCALE);   /* 标签黑字（带裁剪+缩放）*/
    fill_rect_c(login_wbuf, LOGIN_W+2*SHADOW, LOGIN_W+2*SHADOW, LOGIN_H+2*SHADOW,
                LOGIN_BX+SHADOW, LOGIN_BY+SHADOW, LOGIN_BW, LOGIN_BH, 0x00101010);   /* 输入框底色（带裁剪）*/
    LOG_INFO("[login]5 alloc");
    struct SHEET *login_sht = sheet_alloc(&shtctl);
    LOG_INFO("[login]6 setbuf");
    sheet_setbuf(login_sht, login_wbuf, LOGIN_W + 2 * SHADOW, LOGIN_H + 2 * SHADOW, COL_INV);
    LOG_INFO("[login]7 pos");
    login_sht->vx0=hr/2-LOGIN_W/2-SHADOW; login_sht->vy0=vr/2-LOGIN_H/2-SHADOW;
    LOG_INFO("[login]8 updown");
    sheet_updown(login_sht, 3);
    LOG_INFO("[login]9 shadow");
    g_shadow_shts[g_shadow_cnt++] = login_sht;   /* ★ 登录窗口也注册为阴影窗口 */
    LOG_INFO("[login]10 cur");
    sheet_updown(cur_sht, shtctl.top);   /* ★ 光标最顶（top 内——不超界——后 updown 的在上） */
    shtctl_refresh_all(&shtctl);   /* ★ 登录窗口创建后必须全屏刷新——否则启动时
                                      显示异常（map 没更新——部分黑）——拖动才恢复 */
    LOG_INFO("[login]12 glogin");
    g_login_sht = login_sht;
    /* ⑦ 注册任务栏按钮（WinDOS 窗口 + 登录窗口），并画到 back_buf */
    g_backfb = back_buf; g_back_sht = sht_back; g_hr2 = (int)hr; g_vr2 = (int)vr;
    if (win_sht) { struct WinSlot *w = &g_wins[g_wincnt++];
      w->sht = win_sht; w->buf = win_buf; w->bw = 200*UI_SCALE+2*SHADOW; w->bh = 120*UI_SCALE+2*SHADOW;
      w->col_inv = COL_INV; w->x = win_sht->vx0; w->y = win_sht->vy0; w->title = "WinDOS"; w->min = 0; w->chrome = 7; }
    { struct WinSlot *w = &g_wins[g_wincnt++];
      w->sht = login_sht; w->buf = login_wbuf; w->bw = LOGIN_W+2*SHADOW; w->bh = LOGIN_H+2*SHADOW;
      w->col_inv = COL_INV; w->x = login_sht->vx0; w->y = login_sht->vy0; w->title = "Login"; w->min = 0; w->chrome = 2;
      w->active = 1; w->active_tick = (u32)g_ticks; }   /* 只能最小化；默认活动 */
    taskbar_draw();
    g_taskbar_paint = taskbar_paint;   /* refresh_all 也要画按钮 */
    shtctl_refresh_all(&shtctl);
    LOG_INFO("STARTUP login");
    /* ── ExFAT 测试：初始化 + 列根目录（fs/exfat.cpp——QEMU 第二块盘）── */
    out_file_str("[KERNEL/FS] exfat-test enter");
    {
        out_file_str("[KERNEL/FS] exfat_init call");
        /* 测试期：不指定盘位（ctrl_kind=0 → 不强制），让 exFAT 探测自己找 exFAT 卷
           （引导卷是 FAT，会被跳过；会命中挂着的那块 exFAT 测试盘）*/
        /* 崩溃黑匣子盘 = 第二块 IDE 盘（QEMU 挂的 disks/windisk.img，
           内容就是 esp/memdisk.img 的副本）。挂它而不是暴力探测：
           这样 exfat_write_file("CRASH.TXT") 直接落在 memdisk 镜像里，
           引导器下次读同一个镜像就能看到。 */
        /* 诊断：4 个 IDE 盘位各读 LBA128，看哪块盘是 ExFAT */
        for (int _c = 0; _c <= 1; _c++) for (int _d = 0; _d <= 1; _d++) {
            u8 _b[512];
            int _r = ide_read_sector(_c, _d, 128, 1, _b);
            char _db[96];
            ksprintf(_db, "[KERNEL/PROBE] ch%d dv%d rd=%d sig=%c%c%c%c%c\n",
                     _c, _d, _r, _r==0?_b[3]:'?', _r==0?_b[4]:'?', _r==0?_b[5]:'?',
                     _r==0?_b[6]:'?', _r==0?_b[7]:'?');
            out_file_str(_db);
            if (_r == 0 && _b[3]=='E'&&_b[4]=='X'&&_b[5]=='F'&&_b[6]=='A'&&_b[7]=='T') {
                exfat_set_dev(1, _c, _d, 128, 0);
            }
        }
        int r = exfat_init();
        out_file_str("[KERNEL/FS] exfat_init done");
        /* exFAT 就绪 → 填黑匣子盘位 + 删掉上次遗留的 CRASH.TXT
           （不删的话每次开机 UEFI 都会弹上次的崩溃信息） */
        if (r == 0) {
            exfat_get_dev(&g_crash_ch, &g_crash_dv, &g_crash_part_lba);
            int dc = crash_clear();
            { char db[80]; ksprintf(db, "[KERNEL/CRASH] cleared=%d dev=%d/%d lba=%d\n",
                                    dc, g_crash_ch, g_crash_dv, (int)g_crash_part_lba);
              out_file_str(db); }
        } else {
            out_file_str("[KERNEL/CRASH] no exfat -> blackbox disabled\n");
        }
        /* ── QEMU 检测：CPUID hypervisor leaf 0x40000000
           QEMU TCG → "TCGTCGTCG"、KVM → "KVMKVMKVM"（真硬件无 hypervisor） ── */
        {
            u32 a, b, c_, d_;
            __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c_), "=d"(d_) : "a"(0x40000000));
            char hv[13];
            *(u32*)(hv + 0) = b; *(u32*)(hv + 4) = c_; *(u32*)(hv + 8) = d_;
            hv[12] = 0;
            int q = (hv[0]=='T'&&hv[1]=='C'&&hv[2]=='G') ||   /* TCGTCGTCG */
                    (hv[0]=='K'&&hv[1]=='V'&&hv[2]=='M');    /* KVMKVMKVM */
            char ndbg[64];
            ksprintf(ndbg, "[CPU/INFO] hypervisor=\"%s\" qemu=%d\n", hv, q);
            out_file_str(ndbg);
            (void)q;   /* 之前这里写"QEMU IDE PIO 损坏"——真凶是 io.h 端口读非 volatile
                          被 -O2 提升（已修）：ATA PIO 读写现在实测正常 */
        }
        /* ── NVMe 探测：PCI 枚举打印（bus 0 所有 dev 的 vid/class——诊断）── */
        {
            char ndbg[160];   /* 装得下最长一行（init=.../SN=.../MN=.../NS=... 约 100 字符）*/
            for (u8 dv = 0; dv < 8; dv++) {
                u32 vid = pci_read(0, dv, 0, 0) & 0xFFFF;
                u32 cls = pci_read(0, dv, 0, 8);
                ksprintf(ndbg, "[KERNEL/NVMe] bus0 dev%d vid=%x cls=%x/%x\n",
                         dv, vid, (cls >> 24) & 0xFF, (cls >> 16) & 0xFF);
                out_file_str(ndbg);
            }
            /* dev4（vid 1B36——QEMU nvme）的 BAR0/BAR1 原始值 */
            {
                u32 b0 = pci_read(0, 4, 0, 0x10);
                u32 b1 = pci_read(0, 4, 0, 0x14);
                ksprintf(ndbg, "[KERNEL/NVMe] dev4 bar0=%x bar1=%x\n", b0, b1);
                out_file_str(ndbg);
            }
            u64 bar = nvme_find();
            ksprintf(ndbg, "[KERNEL/NVMe] find=%lx\n", bar);
            out_file_str(ndbg);
            if (bar) {
                u32 cap_lo = *(volatile u32*)(bar + 0x00);
                u32 cap_hi = *(volatile u32*)(bar + 0x04);
                ksprintf(ndbg, "[KERNEL/NVMe] CAP=%x.%x\n", cap_hi, cap_lo);
                out_file_str(ndbg);

                /* ── 控制器初始化：Admin 队列 + CC.EN → 等 CSTS.RDY ── */
                int ni = nvme_init();
                ksprintf(ndbg, "[KERNEL/NVMe] init=%d CSTS=%x AQA=%x ASQ=%lx ACQ=%lx\n",
                         ni, nvme_read32(bar, NVME_CSTS),
                         nvme_read32(bar, NVME_AQA), (u64)g_nvme.asq, (u64)g_nvme.acq);
                out_file_str(ndbg);

                /* ── IDENTIFY：拿控制器信息（型号 / 序列号 / 命名空间数）── */
                if (ni == 0) {
                    u8 *id = (u8*)page_alloc(1);
                    if (id) {
                        int ir = nvme_identify(1, 0, id);
                        ksprintf(ndbg, "[KERNEL/NVMe] IDENTIFY(ctrl)=%d\n", ir);
                        out_file_str(ndbg);
                        if (ir == 0) {
                            /* IDENTIFY Controller 布局：
                               [0-1]=VID [2-3]=SSVID [4-23]=SN(20B ASCII)
                               [24-63]=MN(40B ASCII) [516-519]=NN(命名空间数) */
                            char sn[21], mn[41];
                            for (int i = 0; i < 20; i++) sn[i] = (char)id[4 + i];
                            sn[20] = 0;
                            for (int i = 0; i < 40; i++) mn[i] = (char)id[24 + i];
                            mn[40] = 0;
                            u32 nn = *(u32*)(id + 516);
                            ksprintf(ndbg, "[KERNEL/NVMe] SN=\"%s\" MN=\"%s\" NS=%d\n",
                                     sn, mn, nn);
                            out_file_str(ndbg);
                        }
                        page_free(id, 1);
                    }

                    /* ── 第 8 步：建 I/O 队列(1) → 写 LBA0 → 读回校验 ── */
                    int qr = nvme_create_io_queues();
                    ksprintf(ndbg, "[KERNEL/NVMe] create_io_q=%d\n", qr);
                    out_file_str(ndbg);

                    /* 先尝试在 NVMe 上挂 exFAT（块层此刻已切到 NVMe）。
                       挂上就走真文件系统；只有空白盘才做裸扇区自测
                       —— 裸写 LBA0 会覆盖 MBR/卷，绝不能在 exFAT 盘上跑。 */
                    { char d1[80]; ksprintf(d1, "[KERNEL/NVMe] before exfat_init: ready=%d g=%x\n",
                                          g_nvme.ready, (u32)(u64)&g_nvme); out_file_str(d1); }
                    int r2 = exfat_init();
                    ksprintf(ndbg, "[KERNEL/FS] exfat_over_nvme=%d\n", r2);
                    out_file_str(ndbg);
                    if (r2 == 0) {
                        struct EXFAT_FILE_INFO f2[8];
                        int n2 = exfat_list_dir(get_root_dir_cluster("KERNEL"), f2, 8);
                        ksprintf(ndbg, "[KERNEL/FS] nvme root entries=%d\n", n2);
                        out_file_str(ndbg);
                        const char *wd2 = "HI FROM EXFAT ON NVME";
                        int w3 = exfat_write_file("NVME.TXT", (const u8*)wd2, 21);
                        ksprintf(ndbg, "[KERNEL/FS] nvme write=%d\n", w3);
                        out_file_str(ndbg);
                        g_exfat_on_nvme = 1;

                        /* ── 多簇 / 覆盖 / 删除 测试（20000B = 5 簇）── */
                        {
                            u8 *big = (u8*)page_alloc(5);
                            u8 *rdb = (u8*)page_alloc(5);
                            if (big && rdb) {
                                for (u32 i = 0; i < 20000; i++) big[i] = (u8)(i * 7 + 3);
                                int wbig = exfat_write_file("BIG.TXT", big, 20000);
                                struct EXFAT_FILE_INFO fb = {};
                                int fok = (exfat_find(get_root_dir_cluster("KERNEL"), "BIG.TXT", &fb) == 0);
                                int rbig = fok ? exfat_read_ex(&fb, rdb) : -9;
                                int same = 0;
                                if (rbig == 0 && fb.data_len == 20000) {
                                    same = 1;
                                    for (u32 i = 0; i < 20000; i++) if (rdb[i] != big[i]) { same = 0; break; }
                                }
                                ksprintf(ndbg, "[KERNEL/FS] BIG w=%d find=%d len=%d r=%d same=%d nf=%d\n",
                                         wbig, fok, (u32)fb.data_len, rbig, same, (u32)fb.no_fat_chain);
                                out_file_str(ndbg);

                                int wov = exfat_write_file("BIG.TXT", big, 100);
                                struct EXFAT_FILE_INFO fo = {};
                                int ook = (exfat_find(get_root_dir_cluster("KERNEL"), "BIG.TXT", &fo) == 0);
                                ksprintf(ndbg, "[KERNEL/FS] OVR w=%d len=%d (expect 100)\n",
                                         wov, (u32)fo.data_len);
                                out_file_str(ndbg);

                                int del = exfat_delete_file("BIG.TXT");
                                struct EXFAT_FILE_INFO fd = {};
                                int still = (exfat_find(get_root_dir_cluster("KERNEL"), "BIG.TXT", &fd) == 0);
                                ksprintf(ndbg, "[KERNEL/FS] DEL r=%d still=%d (expect 0/0)\n", del, still);
                                out_file_str(ndbg);

                                page_free(big, 5);
                                page_free(rdb, 5);
                            } else out_file_str("[KERNEL/FS] big buf alloc FAIL\n");
                        }
                        g_exfat_on_nvme = 1;
                    }
                    if (qr == 0 && r2 != 0) {
                        u8 *wb = (u8*)page_alloc(1);
                        u8 *rb = (u8*)page_alloc(1);
                        if (wb && rb) {
                            const char *msg = "HI FROM NVME";
                            for (int i = 0; i < 512; i++) wb[i] = 0;
                            for (int i = 0; msg[i] && i < 511; i++) wb[i] = (u8)msg[i];

                            int wr2 = nvme_rw(0x01, 1, 16384, 1, wb);   /* WRITE LBA16384（8MB 偏移，避开 MBR/卷头）*/
                            ksprintf(ndbg, "[KERNEL/NVMe] WRITE lba16384=%d\n", wr2);
                            out_file_str(ndbg);

                            for (int i = 0; i < 512; i++) rb[i] = 0;
                            int rd2 = nvme_rw(0x02, 1, 16384, 1, rb);   /* READ  LBA16384 */
                            ksprintf(ndbg, "[KERNEL/NVMe] READ lba16384=%d data=\"%s\"\n",
                                     rd2, (char*)rb);
                            out_file_str(ndbg);

                            page_free(wb, 1);
                            page_free(rb, 1);
                        } else {
                            out_file_str("[KERNEL/NVMe] dma buf alloc FAIL\n");
                        }
                    }
                }
            }
        }
        /* ── 日志落盘：NVMe 就绪后启用（此后 out_str 同时写串口 + 盘）──
           挂在裸扇区（LBA 2048 起 = 1MB 偏移），不依赖文件系统 */
        {
            char lb[96];
            int lr;
            if (g_exfat_on_nvme) { log_set_sink(filelog_sink); lr = 0; }   /* 文件日志：盘上 WINDOS.LOG */
            else lr = logdisk_init();                                     /* 空白盘：裸扇区日志 */
            ksprintf(lb, "[KERNEL/INFO] log=%s (r=%d)\n",
                     g_exfat_on_nvme ? "WINDOS.LOG" : "raw lba2048", lr);
            out_file_str(lb);
        }
        if (r == 0) {
            out_file_str("[KERNEL/FS] exFAT init OK\n");
            struct EXFAT_FILE_INFO infos[32];
            int n = exfat_list_dir(get_root_dir_cluster("KERNEL"), infos, 32);
            char dbg[80];
            ksprintf(dbg, "[KERNEL/FS] root entries: %d\n", n);
            out_file_str(dbg);
            for (int i = 0; i < n && i < 32; i++) {
                ksprintf(dbg, "[KERNEL/FS]   %s  size=%d %s\n",
                         infos[i].name, (u32)infos[i].data_len,
                         infos[i].is_dir ? "[DIR]" : "");
                out_file_str(dbg);
            }
            /* ── 验证文件数据读取：读第一个文件内容打印 ── */
            if (n > 0) {
                u8 fbuf[64];
                if (exfat_read_file(infos[0].first_cluster,
                                    infos[0].data_len, fbuf) == 0) {
                    fbuf[infos[0].data_len] = 0;
                    ksprintf(dbg, "[KERNEL/FS] content: %s\n", fbuf);
                    out_file_str(dbg);
                } else {
                    out_file_str("[KERNEL/FS] read FAIL\n");
                }
            }
            /* ── 写文件测试：创建 TEST.TXT → 读回验证 ── */
            {
                const char *wdata = "exFAT read/write";
                int wr = exfat_write_file("TEST.TXT", (const u8*)wdata, 14);
                if (wr == 0) {
                    out_file_str("[KERNEL/FS] write OK\n");
                    struct EXFAT_FILE_INFO wfi = {};   /* 初始化——未初始化记录类型（Clang-Tidy 警告）潜在崩溃 */
                    if (exfat_find(get_root_dir_cluster("KERNEL"), "TEST.TXT", &wfi) == 0) {
                        u8 rbuf[64];
                        if (exfat_read_file(wfi.first_cluster, wfi.data_len, rbuf) == 0) {
                            rbuf[wfi.data_len] = 0;
                            ksprintf(dbg, "[KERNEL/FS] readback: %s\n", rbuf);
                            out_file_str(dbg);
                        }
                    }
                } else {
                    ksprintf(dbg, "[KERNEL/FS] write FAIL r=%d\n", wr);
                    out_file_str(dbg);
                }
            }
        } else {
            char dbg[48]; ksprintf(dbg, "[KERNEL/FS] exFAT init FAIL r=%d\n", r);
            out_file_str(dbg);
        }
    }
    /* ═══════════════ 主循环（登录界面阶段）═══════════════
       事件驱动：无输入就 io_stihlt（开中断+停机——省电，被中断唤醒）
       有键盘输入 → 处理（登录输入/Shift/CapsLock/Ctrl+Shift+B）
       鼠标 → 不在主循环了！isr2c 中断里直接处理（见 sys/isr.h）
       每 200 个时钟 tick 打印一次心跳日志（证明系统活着） */
    out_file_str("[KERNEL/FS] mainloop enter\n");
    volatile u32 last_tick = 0; int hb = 0;
    /* back_to_kernel 的落点：记在「进入 for 之前」——那时 for 的局部变量已就位 */
    __asm__ volatile("movq %%rsp, %0" : "=r"(g_mainloop_rsp));
    u32 t0_sec = (u32)info->tm_hour * 3600 + (u32)info->tm_min * 60 + (u32)info->tm_sec;   /* GetTime 初始时间转秒 */
    LOG_INFO("Mainloop entering.");
    for (u64 n = 0; true; n++) {
    mainloop_top:;
        io_cli();
        /* ORIGINAL: NO per-frame sheet_updown — cursor top is handled in the
           click handler only (sheet_updown(cur_sht, top) there). Per-frame
           reorder interleaves with sheet_slide refreshes → crash. */
        if(g_ticks != last_tick){
            last_tick = g_ticks;
            hb++;
            if(hb % 200 == 0){
                /* 心跳只进串口（不落盘：否则盘上大半都是 SYSTEM ALIVE） */
                char dbg[64];
                ksprintf(dbg, "[KERNEL/INFO] t=%d i21=%d um=%x SYSTEM ALIVE\n", g_ticks, _isr21_fires, (u32)user_marker);
                out_str_serial(dbg);
                if (g_exfat_on_nvme) filelog_flush();   /* 文件日志 */
                else logdisk_flush();                   /* 裸扇区日志 */
            }
            /* 登录输入框光标闪烁（每 0.5s）：直接调 login_repaint_edit()，
               它内部按当前 active/focus 状态重画，并从 h=0 起刷新（阴影不会叠加）*/
            if (!logged_in && login_sht && g_login_active && g_login_focus_edit
                && (g_ticks % 50 == 0)) {
                login_repaint_edit();
            }
            if(g_ticks % 100 == 0){
                /* 任务栏时钟（GetTime 初始时间 + PIT 累加——走字） 不管他*/
                u32 now = t0_sec + g_ticks / 100;
                u8 rh = (u8)(now / 3600 % 24);
                u8 rm = (u8)(now / 60 % 60);
                char tbuf[8];
                tbuf[0] = '0' + rh / 10; tbuf[1] = '0' + rh % 10;
                tbuf[2] = ':';
                tbuf[3] = '0' + rm / 10; tbuf[4] = '0' + rm % 10;
                tbuf[5] = 0;
                for (int yy = 0; yy < 20; yy++) for (int xx = 0; xx < 56; xx++)
                    back_buf[(vr - 20 + yy) * hr + (hr - 56 + xx)] = 0x00000000;
                put_str_c(back_buf, hr, hr, vr, hr - 52, vr - 14, tbuf, 0x00FFFFFF);   /* 带裁剪：坐标来自 hr/vr */
                sheet_refresh(sht_back, hr - 56, vr - 20, hr, vr);
            }
        }
        u8 d;  // 键盘扫描码
        if(fg(&kfifo,&d)){   // 从键盘 FIFO 取一个扫描码（中断塞进来的）
            io_sti();
            {char dbg[32]; ksprintf(dbg,"[KERNEL/INFO] k=%02X",d); LOG_INFO(dbg);}
            if(d<0x80){   // 按下键（<0x80）；>=0x80 是释放
                if(d==0x3B){ if(win_sht) win_minimize(win_sht); continue; }
                if(d==0x3C){ if(win_sht) win_maximize(win_sht); continue; }
                if(d==0x3D){ if(win_sht) win_restore_for_drag(win_sht, 600, 300); continue; }   /* DEBUG: F3 = 模拟拖拽还原 */   /* DEBUG: F2 = 最大化/还原 */   /* DEBUG: F1 = 最小化 WinDOS 窗口 */
                // 扫描码 → 字符（Shift 按下用 keytable1，否则 keytable0）
                char s0 = (key_shift==0) ? keytable0[d] : keytable1[d];
                // 大小写规则（原版）：大写字母在
                //   CapsLock 关 + 无 Shift  → 转小写
                //   CapsLock 开 + 有 Shift  → 转小写
                // （即 CapsLock 与 Shift 互反）
                if('A'<=s0&&s0<='Z'){
                    if(((key_leds&4)==0&&key_shift==0)||((key_leds&4)!=0&&key_shift!=0))
                        s0+=0x20;
                }
                if(!logged_in){   // 还没登录 → 处理登录输入
                    if(s0==0x0a){ /* 回车：检查用户名 */
                        LOG_INFO("[login] enter");
                        login_buf[login_len]=0;
                        out_file_str("\n[LOGIN] user='");
                        out_str(login_buf);
                        out_file_str("'\n");
                        /* Sysdebug → Ring 1, everyone else → Ring 3 */
                        int ring = (login_buf[0]=='S'&&login_buf[1]=='y'&&login_buf[2]=='s'
                                   &&login_buf[3]=='d'&&login_buf[4]=='e'&&login_buf[5]=='b'
                                   &&login_buf[6]=='u'&&login_buf[7]=='g'&&login_buf[8]==0) ? 1 : 3;
                        {char dbg[32]; ksprintf(dbg,"[KERNEL/TO USER/LOGIN] ring=%d",ring);
                            out_file_str(dbg);
                            out_file_str("\n");}
                        logged_in=1;
                        LOG_INFO("[login] ok");
                        unsigned char un[1000];
                        int len = ksprintf((char*)un, "{username:%s}", login_buf);
                        exfat_write_file("Login.lgi", un, (u64)len);
                        /* 登录完成——销毁登录窗口（不让它留在桌面上）
                           然后全屏刷新一次（画掉窗口残留）。
                           整个拆除→sysret 窗口内关中断：否则 isr2c 会在
                           sheet_free/shtctl_refresh_all 中间重入图层表。
                           sysret 从 R11(0x202) 恢复 IF=1——用户态照常有中断。 */
                        if (g_exfat_on_nvme) filelog_flush();
                        io_cli();
                        win_remove(login_sht);      /* 任务栏里也删掉 Login 按钮 */
                        sheet_free(login_sht);
                        LOG_INFO("[login] freed");
                        shtctl_refresh_all(&shtctl);
                        LOG_INFO("[login] refreshed");
                        {char dbg[32]; ksprintf(dbg,"J%d ",ring); out_str(dbg);}
                        LOG_INFO("[login] jump_user");
                        /* 记下回到主循环的位置（用户程序 ExitProcess 后跳回这里）*/
                        g_back_rsp = g_mainloop_rsp;   /* 用主循环的栈，不是这个分支的 */
                        g_back_rip = (u64)&&mainloop_top;
                        /* 先试从盘上加载 APP.BIN（ELF64 或 PE32+）；
                           没有就退回编进内核的 user_main —— 这样改程序不用重编内核 */
                        u64 entry = (u64)user_main;
                        {
                            struct EXFAT_FILE_INFO fi = {};
                            if (exfat_find(get_root_dir_cluster("KERNEL"), "APP.BIN", &fi) == 0 && fi.data_len > 0) {
                                u32 pages = (u32)((fi.data_len + 4095) / 4096);
                                u8 *buf = (u8 *)page_alloc(pages > 0 ? pages : 1);
                                if (buf && exfat_read_ex(&fi, buf) == 0) {
                                    struct LoadedImage img = {};
                                    int lr = load_image(buf, fi.data_len, &img);
                                    { char db[96]; ksprintf(db, "[KERNEL/LOAD] APP.BIN %d B -> r=%d fmt=%d entry=%lx\n",
                                                            (int)fi.data_len, lr, img.fmt, img.entry); out_file_str(db); }
                                    if (lr == 0) entry = img.entry;
                                } else out_file_str("[KERNEL/LOAD] APP.BIN read fail\n");
                                if (buf) page_free(buf, pages > 0 ? pages : 1);
                            } else {
                                out_file_str("[KERNEL/LOAD] no APP.BIN, using builtin user_main\n");
                            }
                        }
                        jump_user(entry, ring);   // ← 跳进用户态（sysret）
                        /* jump_user 不会返回：用户程序 ExitProcess 后由 back_to_kernel
                           直接跳回主循环顶部（g_back_rip 指向 mainloop_top）*/
                    } else if (!g_login_active) {
                        /* 非活动窗口：不处理任何编辑键（输入被忽略）*/
                    } else if(s0==0x08){ /* Backspace */
                        if(login_len>0) login_len--;
                    } else if(s0>=' '&&login_len<31){
                        login_buf[login_len++]=s0;
                    }
                    /* 重画登录窗口里的输入框：先清空区域(黑)，再写当前输入内容 */
                    /* 清输入框：偏移/步长必须与初始化那处一致
                       （此前这里写成 (40+y)*400+(160+x)——少 SHADOW、步长也错 → 删不干净留残影） */
                    fill_rect_c(login_wbuf, LOGIN_W+2*SHADOW, LOGIN_W+2*SHADOW, LOGIN_H+2*SHADOW,
                                LOGIN_BX+SHADOW, LOGIN_BY+SHADOW, LOGIN_BW, LOGIN_BH, 0x00101010);   /* 清输入框（带裁剪）*/
                    char line[40];
                    for(int i=0;i<login_len&&i<31;i++) line[i]=login_buf[i];
                    /* 光标：只有「活动 + 输入框有焦点」才显示，形状是竖线 '|'，0.5s 闪一次 */
                    if (g_login_active && g_login_focus_edit && ((g_ticks / 50) & 1) == 0) {
                        line[login_len > 31 ? 31 : login_len] = '|';
                        line[(login_len > 31 ? 31 : login_len) + 1] = 0;
                    } else {
                        line[login_len>31?31:login_len]=0;
                    }
                    put_str_cs(login_wbuf, LOGIN_W + 2 * SHADOW, LOGIN_W + 2 * SHADOW, LOGIN_H + 2 * SHADOW,
                               LOGIN_BX + 8 + SHADOW, LOGIN_BY + SHADOW + 4, line,
                               g_login_active ? 0x00FFFFFF : 0x00808080, UI_SCALE);
                    io_cli();  /* 图层操作——不能被 isr2c 打断 */
                    sheet_refresh(login_sht, LOGIN_BX - 8 + SHADOW, LOGIN_BY - 8 + SHADOW, LOGIN_BX + LOGIN_BW + 8 + SHADOW, LOGIN_BY + LOGIN_BH + 8 + SHADOW);
                    io_sti();
                }
            }
            if(d==0x2a) key_shift|=1;
            if(d==0x36) key_shift|=2;
            if(d==0xaa) key_shift&=~1;
            if(d==0xb6) key_shift&=~2;
            if(d==0x3a){   // CapsLock：切换 LED 状态，并给键盘发 LED 命令(0xED)
                key_leds^=4;
                for(int j=0;j<0x2000;j++){if((in8(0x64)&2)==0)break;}  // 等键盘控制器就绪
                out8(0x60,0xED);
                for(int j=0;j<0x2000;j++){if((in8(0x64)&2)==0)break;}
                out8(0x60,key_leds);
            }
            if(d==0xFF){ /* PS/2 error/resend — keyboard state unknown; clear
                           ghost keys so random bytes can't fake Ctrl+Shift+B */
                for(int i=0;i<256;i++) keystatus[i]=0;
            } else if(d<0x80) keystatus[d]=1;
            else keystatus[d&0x7F]=0;
            /* 调试热键：Ctrl+Shift+B → 故意蓝屏（死屏）
               用真实的 Shift 状态(key_shift)判断——keystatus 可能被 0xFF
               错误字节污染（幽灵键），之前误触发过，所以双保险。
               单键触发：连按三下 Z（0x2C）。普通字母键一定收得到——
               实测 F12 被 GTK 吞、反斜杠 0x2B 不在 keytable0 里。 */
            {   static int zz = 0;
                if(d == 0x2C) { zz++; if(zz >= 3) { bsod_triggered = 1; } }
                else if(d == 0xAC) { /* 松开不清零：连按不要求精确时序 */ }
            }
            if(!bsod_triggered && ((keystatus[0x1D]&&(key_shift!=0)&&keystatus[0x30])
                                   || bsod_triggered)){
                bsod_triggered=1;
                LOG_CRITICAL("User triggered panic (Ctrl+Shift+B / F12)");
                panic("USER_CTRL_SHIFT_B");
            }
        } else {
            io_stihlt();  /* 无输入 → 开中断+停机（睡眠，被中断唤醒）
                           鼠标全在 isr2c 中断里处理（复制自原来这里的代码），
                           所以登录界面和用户态下窗口都能拖 */
        }
    }
}
// C++ 运行库 stub（裸机没有标准库，链接器需要这些符号）
void operator delete(void*,unsigned long){}
extern "C" void __cxa_atexit(){}
extern "C" void *memset(void*d,int v,unsigned long n){unsigned char*p=(unsigned char*)d;while(n--)*p++=(unsigned char)v;return d;}

/* syscall 实现放在最后：它要用 g_wins / win_kill 等本文件的定义 */
#include "sys/systemcalls.h"
