#pragma once

#include <stddef.h>

#include "esp_err.h"

/**
 * @brief 安装日志环形缓冲：挂钩 ESP_LOG 输出，在内存中保存最近 N 行日志供 /logs 接口读取
 * @returns ESP_OK 成功；内存分配失败返回 ESP_ERR_NO_MEM
 */
esp_err_t log_ring_install(void);

/**
 * @brief 把环形缓冲中的最近日志按时间顺序（旧→新）拼成文本复制到 dst
 * @param dst 输出缓冲区（函数内会自动以 '\0' 结尾）
 * @param cap dst 的字节容量（<=0 视为无效）
 * @returns 实际写入的字节数（不含结尾 '\0'）；无日志时返回 0
 */
size_t log_ring_copy(char *dst, size_t cap);

/**
 * @brief 获取环形缓冲最多能容纳的文本字节数（供调用方分配合适的堆缓冲）
 * @returns 最大字节数
 */
size_t log_ring_max_bytes(void);
