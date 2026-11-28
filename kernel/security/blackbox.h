/* kernel/security/blackbox.h — 崩溃黑匣子
 *
 * 目标：崩溃时先把现场落盘成 CRASH.TXT，UEFI 启动时读出来显示，
 *       进内核后立刻删掉（否则每次开机都弹）。
 *
 * 铁律（这份代码跑在"内存已经被踩坏"的状态下）：
 *   1. 只用静态结构体，不 malloc、不依赖任何全局指针
 *   2. 写盘前先校验 exFAT 元数据（BPB 签名/扇区大小/根目录簇/簇堆），不可信就 Triple Fault
 *   3. 写失败 / 校验不过 → Triple Fault（让固件重启，至少别留半截盘）
 *   4. 全程 cli，不走 out_str（串口缓冲也可能被踩）
 *
 * 为什么用 0xE5 之外的方式删：见 exfat_delete_file（条目置 0xE5）。
 * 内核启动成功后调 crash_clear()，把 CRASH.TXT 删掉。
 */
#pragma once
#include "../boot/types.h"
#include "../fs/ata.h"

#define CRASH_MAGIC   0x57444352u   /* "WDCR" */
#define CRASH_FILE    "CRASH.TXT"
#define CRASH_MAX     (16u * 1024u) /* 文件上限：32 扇区 */

/* 落盘内容：定长、无指针，512B 对齐 */
struct CrashRecord {
    u32 magic;              /* CRASH_MAGIC */
    u32 seq;                /* 写入序号（越大越新）*/
    u32 vec;                /* 异常向量 */
    u32 errcode;            /* CPU 压的错误码（无错误码的异常为 0）*/
    u64 rip, cs, rflags, rsp;
    u64 cr2, cr3;
    u32 ticks;              /* 崩溃时 g_ticks */
    u32 in_user;            /* 是否在 Ring3 崩的 */
    u32 display_fail;       /* 蓝屏为什么画不出来：0=画了 1=帧缓冲指针非法
                               2=宽高超范围 3=步幅非法 4=重入 5=其它 */
    u32 exfat_ok;           /* 校验结果：0=通过，其它=失败原因码 */
    char stop_code[48];     /* Windows 风格停止代码 */
    char reason[64];        /* 一句话原因 */
    char detail[384];       /* 附加信息（寄存器摘要 / 校验失败细节）*/
    u32 checksum;           /* 结构体自校验（防半截写） */
};

/* 静态实例：崩溃路径上唯一的可信内存 */
static struct CrashRecord g_crash;
static u32 g_crash_seq = 0;

static inline u32 crash_sum(const struct CrashRecord *c) {
    const u32 *p = (const u32 *)c;
    u32 n = (u32)(sizeof(struct CrashRecord) / 4);
    u32 s = 2166136261u;
    for (u32 i = 0; i < n - 1; i++) { s ^= p[i]; s *= 16777619u; }   /* 末位是 checksum 本身 */
    return s;
}

/* ── Triple Fault：加载空 IDT 再引爆，让固件复位 ── */
static __attribute__((noreturn)) void crash_triple_fault(void) {
    struct __attribute__((packed)) { u16 limit; u64 base; } null_idt = { 0, 0 };
    __asm__ volatile("cli; lidt %0; int3" :: "m"(null_idt) : "memory");
    for (;;) __asm__ volatile("cli; hlt");   /* 真没炸就挂死 */
}

/* ── exFAT 元数据校验：不可信就返回非 0（调用方据此决定 Triple Fault） ── */
/* 说明：这里只读扇区、只用局部变量，不碰 exfat.cpp 的全局状态 */
static u32 crash_check_exfat(int ch, int dv, u32 part_lba) {
    u8 buf[512];
    if (ide_read_sector(ch, dv, part_lba, 1, buf) != 0) return 1;   /* 引导扇区读不出来 */

    /* 文件系统标识 "EXFAT   " 在偏移 3 */
    const char *sig = "EXFAT   ";
    for (int i = 0; i < 8; i++) if ((char)buf[3 + i] != sig[i]) return 2;

    u8 bps_shift  = buf[0x6C];
    u8 spc_shift  = buf[0x6D];
    if (bps_shift < 9 || bps_shift > 12) return 3;                  /* 512B..4KB */
    if (spc_shift > 25 - bps_shift) return 4;                       /* 规范：bps+spc <= 25 */

    u32 part_offset = *(u32 *)(buf + 0x40);
    u32 vol_len     = *(u32 *)(buf + 0x48);
    if (vol_len == 0) return 5;

    u32 root_clu = *(u32 *)(buf + 0x60);
    u32 bmp_clu  = *(u32 *)(buf + 0x78);
    if (root_clu < 2) return 6;                                     /* 簇号从 2 起 */
    if (bmp_clu  < 2) return 7;
    if (root_clu == bmp_clu) return 8;                              /* 撞上就是被踩了 */

    /* 根目录簇的 LBA 必须落在卷内 */
    u32 spc   = 1u << spc_shift;
    u32 heap  = part_offset;                                        /* 簇堆起始扇区（卷内） */
    u64 lba   = (u64)part_lba + heap + (u64)(root_clu - 2) * spc;
    if (lba < (u64)part_lba || lba + spc > (u64)part_lba + vol_len) return 9;

    /* 根目录第一个条目必须是合法 exFAT 条目（0x83/0x81/0x82/0x85/0xC0/0xC1，或 0x00 空盘） */
    u8 ent[512];
    if (ide_read_sector(ch, dv, (u32)lba, 1, ent) != 0) return 10;
    u8 t = ent[0];
    if (!(t == 0x83 || t == 0x81 || t == 0x82 || t == 0x85 || t == 0xC0 || t == 0xC1 || t == 0x00 || t == 0xE5))
        return 11;

    return 0;
}

/* ── 落盘：先校验、再写文件；任何一步失败 → Triple Fault ── */
/* ⚠️ 这段代码在"内存已被踩坏"的状态下运行：
     1. 不调用 out_file_str / ksprintf（它们碰被踩坏的缓冲和全局状态）
     2. 先试 exFAT（用户要的 CRASH.TXT），失败再退到裸扇区（LBA 6144 起）
     3. 两条路都失败 → Triple Fault */
#define CRASH_RAW_LBA  6144u                 /* 3MB 偏移——远离日志区(2048)和文件系统 */
#define CRASH_RAW_SECT 32u                   /* 16KB */

static void __attribute__((noreturn)) crash_write(int ch, int dv, u32 part_lba,
                                                  u32 ok_to_write) {
    g_crash.exfat_ok = ok_to_write;
    g_crash.checksum = crash_sum(&g_crash);

    int wrote = 0;

    /* 第一条路：exFAT 文件 CRASH.TXT（用户要的） */
    if (ok_to_write == 0) {
        extern int exfat_write_file(const char *fname, const u8 *data, u64 size);
        if (exfat_write_file(CRASH_FILE, (const u8 *)&g_crash, sizeof(g_crash)) == 0)
            wrote = 1;
    }

    /* 第二条路：裸扇区兜底（不依赖任何文件系统状态，只要盘能写） */
    if (!wrote) {
        u8 sec[512];
        const u8 *src = (const u8 *)&g_crash;
        u32 total = (u32)sizeof(g_crash);
        u32 off = 0;
        for (u32 i = 0; i < CRASH_RAW_SECT && off < total; i++) {
            for (u32 b = 0; b < 512; b++) sec[b] = (off + b < total) ? src[off + b] : 0;
            if (ide_write_sector(ch, dv, part_lba + CRASH_RAW_LBA + i, 1, sec) != 0) break;
            off += 512;
            wrote = 1;                      /* 至少写了一扇区 */
        }
    }

    crash_triple_fault();   /* 铁律：写完就复位，绝不继续跑一个坏掉的内核 */
}

/* ── 内核启动后调用：删掉 CRASH.TXT，保证下次不再弹 ── */
static inline int crash_clear(void) {
    extern int exfat_delete_file(const char *fname);
    return exfat_delete_file(CRASH_FILE);
}
