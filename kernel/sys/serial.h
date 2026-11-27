/* sys/serial.h — COM1 debug output */
#pragma once
#include "../drivers/io.h"

static inline void serial_putc(char c) {
    for(volatile int _t=0; _t<200000; _t++){ if(in8(0x3FD) & 0x20) break; }  // Tx ready w/ timeout
    out8(0x3F8, c);
}

/* 日志落盘钩子：默认空 = 只写串口；FS/NVMe 就绪后由 logdisk_init() 装上 */
typedef void (*LogSink)(const char *);
static LogSink g_log_sink = 0;
static inline void log_set_sink(LogSink f) { g_log_sink = f; }

/* 关中断跑一段（保存/恢复原 IF）——串口是逐字节裸写 COM1、没有缓冲，
   如果 ISR 在中途插进来写自己的行，字符会被挤掉/覆盖，日志看起来就是
   "HELLO FROM RI[KERNEL/USER]...NG3" 这种残缺串。日志宁可慢一点也要整行。*/
#define LOG_ATOMIC_BEGIN()  unsigned long long _fl; __asm__ volatile("pushfq; popq %0; cli" : "=r"(_fl) :: "memory")
#define LOG_ATOMIC_END()    __asm__ volatile("pushq %0; popfq" :: "r"(_fl) : "memory")

static inline void out_str(const char *s) {
    LOG_ATOMIC_BEGIN();
    if (g_log_sink) g_log_sink(s);
    while (*s) serial_putc(*s++);
    LOG_ATOMIC_END();
}

/* 仅串口（心跳之类的高频日志走这条，不落盘——否则盘上大半是心跳） */
static inline void out_str_serial(const char *s) {
    LOG_ATOMIC_BEGIN();
    while (*s) serial_putc(*s++);
    LOG_ATOMIC_END();
}

static inline void out_file_str(const char *s) {
    out_str(s);  /* 别名：现在串口 + 盘都写 */
}
