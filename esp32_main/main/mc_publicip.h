/*
 * mc_publicip.h - 查询并打印 ESP32 的公网出口 IP
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* 启动后台查询任务（WiFi 连上后调用，异步，不阻塞启动） */
void mc_publicip_start(void);

/* 当前查到的公网 IP（未查到为 "未获取"） */
const char *mc_publicip_get(void);

#ifdef __cplusplus
}
#endif
