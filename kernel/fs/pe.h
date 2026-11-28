/* fs/pe.h — PE32+ (x86-64) 可执行文件加载器
 *
 * 支持：静态链接的 PE32+ EXE，按 ImageBase 装载（非 ASLR）。
 * 不支持：DLL、重定位（.reloc 有也忽略——要求按原 ImageBase 装载）、
 *         TLS、资源、SEH。
 *
 * 导入表（.idata）怎么做：
 *   程序里 call [__imp_CreateWindow] 时，IAT 项必须已经被填成函数地址。
 *   我们不做 DLL——内核 API 全部是 syscall。所以做法是：
 *     1. 加载时为每个 import 找一个 stub（mov eax,num; syscall; ret）
 *     2. 把 stub 地址写进 IAT
 *   名字 → syscall 号的表在下面 g_api_table[]。找不到就返回失败（不静默）。
 *
 * 结构参考 Microsoft PE/COFF 规范 §6.3（Section Table）、§6.4（Import Table）。
 */
#pragma once
#include "../boot/types.h"
#include "../desk/page.h"
#include "image.h"

/* ── PE 结构（只取用得到的字段）── */
struct PeDosHdr { u16 e_magic; u16 e_csum; u16 e_rel; u16 e_ss; u16 e_sp;
                  u16 e_csum2; u16 e_ip; u16 e_cs; u16 e_lfarlc; u16 e_ovno;
                  u16 e_res[4]; u16 e_oemid; u16 e_oeminfo; u16 e_res2[10];
                  u32 e_lfanew; } __attribute__((packed));

struct PeFileHdr { u16 Machine; u16 NumberOfSections; u32 TimeDateStamp;
                   u32 PointerToSymbolTable; u32 NumberOfSymbols;
                   u16 SizeOfOptionalHeader; u16 Characteristics; } __attribute__((packed));

struct PeOptHdr64 {
    u16 Magic;                  /* 0x20B = PE32+ */
    u8  MajorLinkerVersion; u8 MinorLinkerVersion;
    u32 SizeOfCode; u32 SizeOfInitializedData; u32 SizeOfUninitializedData;
    u32 AddressOfEntryPoint;    /* RVA */
    u32 BaseOfCode;
    u64 ImageBase;
    u32 SectionAlignment;
    u32 FileAlignment;
    u16 MajorOSVersion; u16 MinorOSVersion;
    u16 MajorImageVersion; u16 MinorImageVersion;
    u16 MajorSubsystemVersion; u16 MinorSubsystemVersion;
    u32 Win32VersionValue;
    u32 SizeOfImage;            /* 装载后总大小（含对齐）*/
    u32 SizeOfHeaders;
    u32 CheckSum;
    u16 Subsystem;
    u16 DllCharacteristics;
    u64 SizeOfStackReserve; u64 SizeOfStackCommit;
    u64 SizeOfHeapReserve;  u64 SizeOfHeapCommit;
    u32 LoaderFlags;
    u32 NumberOfRvaAndSizes;
    /* DataDirectory[16] 紧跟其后；Import = 下标 1 */
} __attribute__((packed));

struct PeSection {
    char Name[8];
    u32 VirtualSize;
    u32 VirtualAddress;         /* RVA */
    u32 SizeOfRawData;
    u32 PointerToRawData;
    u32 PointerToRelocations;
    u32 PointerToLinenumbers;
    u16 NumberOfRelocations;
    u16 NumberOfLinenumbers;
    u32 Characteristics;
} __attribute__((packed));

struct PeImportDesc {           /* 20 字节 */
    u32 OriginalFirstThunk;     /* RVA → 名字表 */
    u32 TimeDateStamp;
    u32 ForwarderChain;
    u32 Name;                   /* RVA → DLL 名 */
    u32 FirstThunk;             /* RVA → IAT（装载时填地址）*/
} __attribute__((packed));

/* ── 内嵌 API stub：每个占 16 字节 ──
      b8 <num:4>  mov eax, num
      0f 05       syscall
      c3          ret
      (填充 7 字节)                                              */
struct ApiStub { u8 code[16]; };

#define API_MAX 32
static struct ApiStub g_api_stubs[API_MAX];
static int g_api_stub_cnt = 0;

/* 名字 → syscall 号（必须和 kernel/WinDOS.h 的 SYS_* 保持一致）*/
struct ApiEntry { const char *name; u32 num; };
static const struct ApiEntry g_api_table[] = {
    { "WriteConsole",          1  },
    { "ExitProcess",           2  },
    { "DisableMaximize",       3  },
    { "DisableMinimize",       4  },
    { "DisableClose",          5  },
    { "TerminateProcess",      6  },
    { "GetCurrentProcess",     7  },
    { "GetTickCount",          8  },
    { "Sleep",                 9  },
    { "GetDesktopResolution", 10  },
    { "DebugPrint",           11  },
    { "FatalError",           12  },
    { "GetMousePos",          13  },
    { "CreateWindow",         14  },
    { "DestroyWindow",        15  },
    { "RenameWindow",         16  },
    { "GetCurrentProcessID",  18  },
};
#define API_TABLE_N (sizeof(g_api_table)/sizeof(g_api_table[0]))

static int pe_str_eq(const char *a, const char *b) {
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

/* 建 stub（同一号复用同一份）*/
static u8 *api_stub_for(u32 num) {
    for (int i = 0; i < g_api_stub_cnt; i++) {
        u32 n = *(u32 *)(g_api_stubs[i].code + 1);
        if (n == num) return g_api_stubs[i].code;
    }
    if (g_api_stub_cnt >= API_MAX) return 0;
    u8 *c = g_api_stubs[g_api_stub_cnt++].code;
    c[0] = 0xB8;                        /* mov eax, imm32 */
    *(u32 *)(c + 1) = num;
    c[5] = 0x0F; c[6] = 0x05;           /* syscall */
    c[7] = 0xC3;                        /* ret */
    for (int k = 8; k < 16; k++) c[k] = 0x90;   /* nop 填充 */
    return c;
}

/* ── PE32+ 加载 ── */
static int load_pe64(const u8 *data, u64 size, struct LoadedImage *out) {
    if (size < sizeof(PeDosHdr)) return -1;
    const PeDosHdr *dos = (const PeDosHdr *)data;
    if (dos->e_magic != 0x5A4D) return -2;          /* 'MZ' */
    if (dos->e_lfanew + 4 + sizeof(PeFileHdr) > size) return -3;
    u32 nt = dos->e_lfanew;
    if (data[nt] != 'P' || data[nt+1] != 'E' || data[nt+2] != 0 || data[nt+3] != 0) return -4;

    const PeFileHdr *fh = (const PeFileHdr *)(data + nt + 4);
    const PeOptHdr64 *oh = (const PeOptHdr64 *)(data + nt + 4 + sizeof(PeFileHdr));
    if (oh->Magic != 0x20B) return -5;              /* 只要 PE32+ */
    if (fh->Machine != 0x8664) return -6;           /* AMD64 */
    if (oh->SizeOfImage == 0 || oh->SizeOfImage > 0x100000) return -7;

    u32 pages = (oh->SizeOfImage + 4095) / 4096;
    u8 *img = (u8 *)page_alloc(pages);
    if (!img) return -8;
    for (u32 i = 0; i < pages * 4096; i++) img[i] = 0;

    /* Section 表紧跟 Optional Header */
    const PeSection *sec = (const PeSection *)((const u8 *)oh + fh->SizeOfOptionalHeader);
    int copied = 0;
    for (u16 i = 0; i < fh->NumberOfSections; i++) {
        const PeSection *s = &sec[i];
        if (s->SizeOfRawData == 0) continue;        /* .bss：已经是 0 */
        if (s->PointerToRawData + s->SizeOfRawData > size) { page_free(img, pages); return -9; }
        if ((u64)s->VirtualAddress + s->SizeOfRawData > (u64)pages * 4096) { page_free(img, pages); return -10; }
        const u8 *src = data + s->PointerToRawData;
        u8 *dst = img + s->VirtualAddress;
        for (u32 k = 0; k < s->SizeOfRawData; k++) dst[k] = src[k];
        copied = 1;
    }
    if (!copied) { page_free(img, pages); return -11; }

    /* ── 导入表：填 IAT ── */
    if (oh->NumberOfRvaAndSizes >= 2) {
        /* DataDirectory[1] = Import Table（RVA + Size），跟在 Optional Header 末尾 */
        const u32 *dd = (const u32 *)((const u8 *)oh + sizeof(PeOptHdr64));
        u32 imp_rva = dd[2], imp_sz = dd[3];
        if (imp_rva && imp_sz) {
            const PeImportDesc *id = (const PeImportDesc *)(img + imp_rva);
            for (int d = 0; d < 64; d++) {
                if (id[d].Name == 0) break;
                u32 oft = id[d].OriginalFirstThunk ? id[d].OriginalFirstThunk : id[d].FirstThunk;
                u64 *names = (u64 *)(img + oft);
                u64 *iat   = (u64 *)(img + id[d].FirstThunk);
                for (int k = 0; k < 256; k++) {
                    u64 thunk = names[k];
                    if (thunk == 0) break;
                    if (thunk & 0x8000000000000000ull) continue;   /* 按序号导入：不支持 */
                    const char *fn = (const char *)(img + (u32)(thunk & 0x7FFFFFFF) + 2);  /* 跳过 Hint */
                    u8 *stub = 0;
                    for (unsigned t = 0; t < API_TABLE_N; t++) {
                        if (pe_str_eq(fn, g_api_table[t].name)) { stub = api_stub_for(g_api_table[t].num); break; }
                    }
                    if (!stub) { page_free(img, pages); return -12; }   /* 未知导入 → 失败，不静默 */
                    iat[k] = (u64)stub;
                }
            }
        }
    }

    out->entry = (u64)img + oh->AddressOfEntryPoint;
    out->base  = (u64)img;
    out->end   = (u64)img + pages * 4096;
    out->pages = pages;
    out->fmt   = 2;
    return 0;
}

static inline int is_pe64(const u8 *d, u64 n) {
    return n >= 2 && d[0] == 'M' && d[1] == 'Z';
}
