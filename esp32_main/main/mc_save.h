/*
 * mc_save.h - SD 卡挂载（16GB TF 卡，SDMMC 4-bit）
 *   客户端文件与世界存档均位于 /sdcard 下。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 初始化 TF 卡供电（GPIO45 + LDO4）并挂载 FAT 文件系统，成功返回 true */
bool mc_save_init(void);

bool mc_save_ready(void);

#ifdef __cplusplus
}
#endif
