/* sys/stdkern.h — kernel internal: one header to rule them all */
#pragma once

#include "../boot/types.h"
#include "../drivers/io.h"
#include "gdt.h"
#include "idt.h"
#include "ps2.h"
#include "isr.h"
#include "../drivers/font_data.h"
#include "../drivers/pid.h"
#include "../window/window.h"
#include "../window/cursor.h"
#include "display.h"
#include "colour.h"
#include "fill.h"
#include "serial.h"
#include "log.h"
#include "stdio.h"
#include "stdarg.h"
#include "exception.h"
#include "fs/loader.h"
#include "sys/draw.h"
#include "sys/panic.h"
#include "build_info.h"
#include "fs/exfat.h"
#include "fs/ata.h"
#include "fs/nvme.h"
#include "desk/page.h"
#include "sys/logdisk.h"
#include "desk/sched.h"
#include "types.h"

/* ── sys/systemcalls.h 里的内核侧实现（k_ 前缀）──
   不能和 WinDOS.h 的用户态 API 同名：那些是 static inline void/int，
   参数相同、只有返回类型不同 → C++ 不允许这种重载。 */
int ep(u32 code);                        /* ExitProcess */
int dis(u32 num, u64 vh);
u64 terp(u64 hProcess, u32 a1);          /* TerminateProcess      */
u64 gcp(void);                           /* GetCurrentProcess     */
u64 gpid(void);
u64 getTicC(void);
int slp(u32 ms);
int getDTReso(u32 *w, u32 *h);
int DbgPrt(const char *s);


