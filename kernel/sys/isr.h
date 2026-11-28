/* sys/isr.h — 中断服务程序（ISR）
   鼠标处理在 isr2c（内核主循环鼠标分支原样复制）——登录界面和用户态都工作
   isr20 = PIT 时钟   isr21 = 键盘   isr2c = 鼠标 */
#pragma once
#include "ps2.h"
#include "../window/window.h"
#include "serial.h"
/* panic 的实现在 kernel.cpp（dead_screen.h 依赖 g_fb 等定义，不能在这里 include） */
static void panic(const char *msg) __attribute__((noreturn));   /* 定义在 kernel.cpp */

/* shared mouse/window state (defined in kernel.cpp) */
extern SHTCTL *g_shtctl;
extern MP g_m; extern int g_mx, g_my;
extern struct SHEET *g_cur_sht, *g_drag_sht, *g_login_sht;
extern int g_mmx, g_mmy;
/* 窗口槽（定义在 kernel.cpp）——点击时需要激活对应窗口 */
#include "winslot.h"
extern struct WinSlot g_wins[];
extern int g_wincnt;
extern void win_activate(int idx);

/* PIT 时钟中断（IRQ0，每 10ms 一次）：
   g_ticks++ 计时（主循环心跳/登录超时用）
   发 EOI(0x60) 告诉 PIC 中断处理完
   注意：这里不再读鼠标——鼠标归 isr2c 独占（之前 isr20 也读 0x60
   和 isr2c 抢数据导致光标乱飞） */
extern "C" volatile u32 user_marker;
extern "C" void isr20_handler() { static int c20=0; static int um_rep=0;
    if (!um_rep && user_marker) { um_rep=1; char b[48]; ksprintf(b, "[KERNEL/USER] ISR sees um=%x (user code ran)\n", (u32)user_marker); out_file_str(b); } if(!c20){out8(0x3F8,'2');out8(0x3F8,'0');out8(0x3F8,':');out8(0x3F8,'\n');c20=1;} extern volatile u32 g_ticks; g_ticks++; out8(0x20,0x60); }
volatile u32 _isr21_fires = 0;
/* 键盘中断（IRQ1）：
   读 0x64 状态：bit5=0 才是键盘数据（bit5=1 是鼠标数据——留给 isr2c）
   键盘扫描码塞进 kfifo（主循环取出来处理）
   每 4096 次打一次串口计数（调试） */
extern "C" void isr21_handler() {
    _isr21_fires++;
    if((_isr21_fires & 0xFFF) == 0){
        /* raw serial: "I<count-hex> " via COM1 0x3F8 */
        u32 v = _isr21_fires;
        out8(0x3F8,'I'); out8(0x3F8,':');
        for(int sh=28; sh>=0; sh-=4){ int n=(v>>sh)&0xF; out8(0x3F8, n<10?'0'+n:'A'+n-10); }
        out8(0x3F8,' '); out8(0x3F8,'\n');
    }
    out8(0x20,0x61);   /* SPECIAL EOI for IRQ1 — original haribote! (0x60 can clear the
                          wrong in-service bit when PIT is also pending → IRQ1 sticks!) */
    u8 s=in8(0x64);
    if((s&0x01) && !(s&0x20)) {
        u8 d = in8(0x60);
        /* 调试热键：按住 Z（0x2C）满 100 tick（≈1 秒）→ 故意崩。
           用"按住时长"而不是"按三下"：连按可能被键盘重复率吞掉，
           而按住不放一定有重复的 0x2C 进来。
           release(0xAC) 清零——这样松开就禁用，不会误触。 */
        static u16 zhold = 0;
        if (d == 0x2C) {
            if (zhold < 200) zhold++;
            if (zhold == 100) {
                out_file_str("[KERNEL/DEBUG] Z held -> panic\n");
                panic("USER_CTRL_SHIFT_B");
            }
        } else if (d == 0xAC) {
            zhold = 0;              /* 松开 → 重新计时 */
        }
        fp(&kfifo, d);
    }
}
/* 鼠标中断（IRQ12）：这里处理鼠标的完整逻辑（点击/拖拽/关闭/光标）
   先发特殊 EOI（0xA0,0x64 + 0x20,0x62——原版 haribote 的做法，
   普通 EOI 会清错 in-service 位导致 IRQ 卡住）
   然后读 0x64：bit5=1 才是鼠标数据（bit5=0 是键盘——留给 isr21） */
/* ── 与 kernel.cpp 同步的 UI 常量（改一处就得两处一起改）──
   SHADOW    : 窗口阴影带宽（draw_win_shadow）
   UI_SCALE  : 窗口/字/光标的放大倍数（标题栏 24*UI_SCALE 高、关闭钮 16*UI_SCALE x 14*UI_SCALE）
   CUR_H     : 光标高 = 16 * UI_SCALE（鼠标边界钳位用） */
#ifndef SHADOW
#define SHADOW 16
#endif
#ifndef UI_SCALE
#define UI_SCALE 2
#endif
#ifndef CUR_H
#define CUR_H (16 * UI_SCALE)
#endif
extern "C" void taskbar_click(int x, int y);
extern "C" void win_closed(struct SHEET *s);
extern "C" void win_minimize(struct SHEET *s);
extern "C" void win_maximize(struct SHEET *s);
extern "C" int  win_is_maximized(struct SHEET *s);
extern "C" void win_restore_for_drag(struct SHEET *s, int mx, int my);   /* ⑦ 任务栏点击（定义在 kernel.cpp）*/
extern "C" void isr2c_handler() {
    static int c2c=0; if(!c2c){out8(0x3F8,'2');out8(0x3F8,'c');out8(0x3F8,':');out8(0x3F8,'\n');c2c=1;}
    out8(0xA0,0x64); out8(0x20,0x62);   /* 特殊 EOI（IRQ12+IRQ2）——原版 */
    u8 s=in8(0x64);
    if((s&0x01)&&(s&0x20)){
        u8 d=in8(0x60);
        /* ── kernel main-loop mouse branch, copied VERBATIM (globals) ── */
        if(md(&g_m,d)!=0){
            /* click detection FIRST (old coords — original order) */
            if((g_m.btn&0x01)!=0){ /* left pressed */
                if(g_mmx<0){ /* normal mode */
                    /* ⑦ 底部 40px 是任务栏：交给 taskbar_click，不参与图层命中 */
                    if(g_my >= (int)g_shtctl->ysize - 40){
                        taskbar_click(g_mx, g_my);
                        /* 点任务栏 = 焦点离开所有窗口 → 登录框变非活动（标题变灰）*/
                        extern u32 g_login_active;
                        extern void login_set_active(int);
                        extern void login_repaint_edit(void);
                        login_set_active(0);
                        login_repaint_edit();      /* 清掉残光标 */
                    }
                    else {
                    /* ORIGINAL: j > 0 — skip sheets[0] = sht_back! */
                    int hit_any = 0;
                    for(int j=g_shtctl->top;j>0;j--){
                        struct SHEET *sht=g_shtctl->sheets[j];
                        if(sht==g_cur_sht) continue;
                        int x=g_mx-sht->vx0, y=g_my-sht->vy0;
                        if(0<=x&&x<sht->bxsize&&0<=y&&y<sht->bysize){
                            u32 pix=sht->buf[y*sht->bxsize+x];
                            if(pix!=(u32)0x00FF00FF){
                                hit_any = 1;
                                if(j<g_shtctl->top-1) sheet_updown(sht, g_shtctl->top-1);
                                sheet_updown(g_cur_sht, g_shtctl->top);
                                /* 点到的窗口成为唯一活动窗口（标题黑字，其它变灰）*/
                                for (int wi = 0; wi < g_wincnt; wi++)
                                    if (g_wins[wi].sht == sht) { win_activate(wi); break; }
                                /* 登录窗口的键盘接收状态跟着激活状态走 */
                                extern void login_set_active(int);
                                extern u32 g_login_focus_edit;
                                login_set_active(sht == g_login_sht ? 1 : 0);
                                /* 只有点在输入框区域内才让输入框获得焦点（显示光标）*/
                                if (sht == g_login_sht) {
                                    g_login_focus_edit =
                                        (x >= 176 + 16 && x < 176 + 16 + 360 &&
                                         y >= 56 + 16 && y < 56 + 16 + 40) ? 1u : 0u;
                                } else {
                                    g_login_focus_edit = 0;
                                }
                                { extern void login_repaint_edit(void); login_repaint_edit(); }
                                /* ★ 判定顺序：关闭 → 最小化 → 标题栏拖动（按钮必须在拖动之前，
                                   否则点按钮会变成拖窗口——之前 minimize 就是这么失效/崩的） */
                                int in_close = (sht!=g_login_sht
                                    && sht->bxsize-SHADOW-21*UI_SCALE<=x && x<sht->bxsize-SHADOW-5*UI_SCALE
                                    && 5*UI_SCALE+SHADOW<=y && y<19*UI_SCALE+SHADOW);
                                int in_max = (sht->bxsize-SHADOW-53*UI_SCALE<=x && x<sht->bxsize-SHADOW-37*UI_SCALE
                                    && 5*UI_SCALE+SHADOW<=y && y<19*UI_SCALE+SHADOW);
                                int in_min = (sht->bxsize-SHADOW-37*UI_SCALE<=x && x<sht->bxsize-SHADOW-21*UI_SCALE
                                    && 5*UI_SCALE+SHADOW<=y && y<19*UI_SCALE+SHADOW);
                                int in_title = (3*UI_SCALE<=x && x<sht->bxsize-3*UI_SCALE
                                    && 3*UI_SCALE+SHADOW<=y && y<21*UI_SCALE+SHADOW);
                                if(in_close){
                                    win_closed(sht);              /* 关闭 = 销毁（含任务栏槽）*/
                                    g_mmx=-1; g_drag_sht=0;
                                } else if(in_max){
                                    win_maximize(sht);
                                    g_mmx=-1; g_drag_sht=0;
                                } else if(in_min){
                                    win_minimize(sht);            /* 最小化 = 隐藏（对象保留）*/
                                    g_mmx=-1; g_drag_sht=0;
                                } else if(in_title){
                                    /* Windows 行为：拖最大化窗口 → 先取消最大化并按光标缩小 */
                                    if(win_is_maximized(sht)) win_restore_for_drag(sht, g_mx, g_my);
                                    g_mmx=g_mx; g_mmy=g_my; g_drag_sht=sht;
                                }
                                break;
                            }
                        }
                    }
                        if (!hit_any) {
                            /* 点到桌面背景 = 焦点离开所有窗口 → 登录框变非活动 */
                            extern void login_set_active(int);
                            extern void login_repaint_edit(void);
                            login_set_active(0);
                            login_repaint_edit();
                        }
                    }   /* end else: 任务栏区域之外 */
                }else{ /* drag mode — Windows-style free movement */
                    int x=g_mx-g_mmx, y=g_my-g_mmy;
                    if(x<-1||x>1||y<-1||y>1){
                        if(g_drag_sht) sheet_slide(g_drag_sht, g_drag_sht->vx0+x, g_drag_sht->vy0+y);
                        g_mmx=g_mx; g_mmy=g_my;
                    }
                }
            } else {
                g_mmx=-1; g_drag_sht=0; /* no button → normal mode */
            }
            /* THEN update cursor position (original order) */
            g_mx+=g_m.x; g_my+=g_m.y;
            if(g_mx<0)g_mx=0;
            if(g_my<0)g_my=0;
            if(g_mx>(int)g_shtctl->xsize-CUR_H)g_mx=g_shtctl->xsize-1;
            if(g_my>(int)g_shtctl->ysize-CUR_H)g_my=g_shtctl->ysize-1;
            if(g_cur_sht) sheet_slide(g_cur_sht, g_mx, g_my);
        }
    }
}
extern "C" void isr_default_handler() {}
extern "C" void isr20(), isr21(), isr2c(), isr_default();
