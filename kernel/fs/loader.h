/* fs/loader.h — 统一的可执行文件加载入口
 *
 *   load_image(文件内容, 大小, &结果)
 *     ├─ 0x7F 'E' 'L' 'F'  → load_elf64()
 *     └─ 'M' 'Z'           → load_pe64()
 *
 * 两者都不支持的格式返回 -1（不猜）。
 */
#pragma once
#include "image.h"
#include "elf.h"
#include "pe.h"

/* 返回 0 成功；<0 = 失败原因
   ELF: -2..-11 / PE: -2..-12（各自文件里有说明）*/
static int load_image(const u8 *data, u64 size, struct LoadedImage *out) {
    if (!data || size < 64) return -1;
    if (is_elf64(data, size)) return load_elf64(data, size, out);
    if (is_pe64(data, size))  return load_pe64(data, size, out);
    return -1;                      /* 不认识的格式 */
}
