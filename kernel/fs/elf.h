/* fs/elf.h — ELF64 可执行文件加载器
 *
 * 只支持 ET_EXEC（固定地址）和 ET_DYN（PIE，按镜像大小找地方放）。
 * 不支持动态链接——程序要用内核 API 就直接 syscall（见 kernel/WinDOS.h）。
 *
 * 装载流程（规范 §Program Loading）：
 *   1. 校验 e_ident（0x7F 'E' 'L' 'F'）
 *   2. 读 e_phoff / e_phnum / e_phentsize
 *   3. 遍历 Program Header，只处理 PT_LOAD
 *   4. 每段：算页数 → page_alloc → 拷文件内容 → 剩余清零（.bss）
 *   5. 返回 e_entry
 *
 * 注意：
 *   · p_vaddr 和 p_offset 的页内偏移必须相等（规范要求），否则无法用
 *     整页拷贝简化实现——这里按段分别 memcpy，不依赖该性质。
 *   · 不处理 PT_INTERP / PT_DYNAMIC / 重定位。
 */
#pragma once
#include "../boot/types.h"
#include "../desk/page.h"
#include "image.h"

/* ELF64 结构（只取用得到的字段）*/
struct Elf64Ehdr {
    u8  e_ident[16];
    u16 e_type;
    u16 e_machine;
    u32 e_version;
    u64 e_entry;
    u64 e_phoff;
    u64 e_shoff;
    u32 e_flags;
    u16 e_ehsize;
    u16 e_phentsize;
    u16 e_phnum;
} __attribute__((packed));

struct Elf64Phdr {
    u32 p_type;
    u32 p_flags;
    u64 p_offset;
    u64 p_vaddr;
    u64 p_paddr;
    u64 p_filesz;
    u64 p_memsz;
    u64 p_align;
} __attribute__((packed));

#define PT_LOAD   1
#define EM_X86_64 62
#define ET_EXEC   2
#define ET_DYN    3

/* ── ELF64 加载 ── */
static int load_elf64(const u8 *data, u64 size, struct LoadedImage *out) {
    if (size < sizeof(Elf64Ehdr)) return -1;
    const Elf64Ehdr *eh = (const Elf64Ehdr *)data;
    if (eh->e_ident[0] != 0x7F || eh->e_ident[1] != 'E' ||
        eh->e_ident[2] != 'L'  || eh->e_ident[3] != 'F') return -2;
    if (eh->e_ident[4] != 2) return -3;             /* EI_CLASS = ELFCLASS64 */
    if (eh->e_machine != EM_X86_64) return -4;
    if (eh->e_type != ET_EXEC && eh->e_type != ET_DYN) return -5;
    if (eh->e_phentsize != sizeof(Elf64Phdr)) return -6;

    u64 lo = ~0ull, hi = 0;
    /* 第一遍：找最低/最高地址，决定分配多少页 */
    for (u16 i = 0; i < eh->e_phnum; i++) {
        const Elf64Phdr *ph = (const Elf64Phdr *)(data + eh->e_phoff + (u64)i * eh->e_phentsize);
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;
        if (ph->p_vaddr < lo) lo = ph->p_vaddr;
        if (ph->p_vaddr + ph->p_memsz > hi) hi = ph->p_vaddr + ph->p_memsz;
    }
    if (lo >= hi) return -7;

    u64 base = lo & ~0xFFFull;
    u64 end  = (hi + 0xFFF) & ~0xFFFull;
    u32 pages = (u32)((end - base) / 4096);
    if (pages == 0 || pages > 256) return -8;       /* 1MB 上限 */

    u8 *img = (u8 *)page_alloc(pages);
    if (!img) return -9;
    for (u32 i = 0; i < pages * 4096; i++) img[i] = 0;   /* 先清零（.bss 靠这个）*/

    /* 第二遍：把每个 PT_LOAD 段拷进去 */
    int loaded = 0;
    for (u16 i = 0; i < eh->e_phnum; i++) {
        const Elf64Phdr *ph = (const Elf64Phdr *)(data + eh->e_phoff + (u64)i * eh->e_phentsize);
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;
        if (ph->p_offset + ph->p_filesz > size) { page_free(img, pages); return -10; }
        u8 *dst = img + (ph->p_vaddr - base);
        const u8 *src = data + ph->p_offset;
        for (u64 k = 0; k < ph->p_filesz; k++) dst[k] = src[k];
        /* p_memsz > p_filesz 的部分已经是 0（上面整块清过）*/
        loaded = 1;
    }
    if (!loaded) { page_free(img, pages); return -11; }

    out->entry = eh->e_entry;
    out->base  = (u64)img;
    out->end   = (u64)img + pages * 4096;
    out->pages = pages;
    out->fmt   = 1;
    return 0;
}

/* 是不是 ELF（只看魔数，用于分发）*/
static inline int is_elf64(const u8 *d, u64 n) {
    return n >= 4 && d[0] == 0x7F && d[1] == 'E' && d[2] == 'L' && d[3] == 'F';
}
