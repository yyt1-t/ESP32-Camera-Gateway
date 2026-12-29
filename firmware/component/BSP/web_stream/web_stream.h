#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/** @brief 初始化网页共享帧池（3 个 PSRAM 帧槽 + 锁），供帧回调与 HTTP 推流并发使用 */
esp_err_t web_stream_init(void);

/** @brief 发布最新一帧 JPEG 到共享帧池（拷入空闲槽并递增序号，无空闲槽则丢弃） */
void web_stream_publish(const uint8_t *jpeg, size_t len);

/** @brief 等待并占用一帧新画面：*last_seq 变化即返回，返回的指针在 release 前有效 */
bool web_stream_acquire(uint32_t *last_seq, const uint8_t **jpeg, size_t *len, uint32_t timeout_ms);

/** @brief 归还 web_stream_acquire 占用的帧槽引用 */
void web_stream_release(const uint8_t *jpeg);
