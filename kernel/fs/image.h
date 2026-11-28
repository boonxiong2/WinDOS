/* fs/image.h — 可执行映像的公共定义（ELF / PE 共用）*/
#pragma once
#include "../boot/types.h"

/* 加载结果 */
struct LoadedImage {
    u64 entry;      /* 入口地址（已经算成实际运行地址）*/
    u64 base;       /* 映像基址（page_alloc 返回的）*/
    u64 end;        /* 映像结束 */
    u32 pages;      /* 占了多少 4KB 页（卸载时 page_free(base, pages)）*/
    u32 fmt;        /* 1 = ELF, 2 = PE */
};

#define IMG_FMT_ELF 1
#define IMG_FMT_PE  2
