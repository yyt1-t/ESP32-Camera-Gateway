#include "log_ring.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#define LOG_RING_LINES     60               /* 保留最近日志行数 */
#define LOG_RING_LINE_LEN  180              /* 每行最大字节数（含 '\0'，超出截断） */

static char *s_lines;                       /* PSRAM 中的环形行缓冲 */
static volatile int s_head;                 /* 下一次写入的行下标 */
static volatile int s_count;                /* 当前有效行数（<= LOG_RING_LINES） */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED; /* 多任务写保护自旋锁 */
static bool s_installed;                    /* 是否已挂钩 vprintf */

/**
 * @brief ESP_LOG vprintf 钩子：原样写串口的同时，把格式化文本拷入环形缓冲
 * @param fmt 格式化字符串
 * @param args 可变参数
 * @returns 串口 vprintf 返回值
 */
static int log_vprintf_hook(const char *fmt, va_list args)
{
    char line[LOG_RING_LINE_LEN];
    va_list copy;

    va_copy(copy, args); // 复制可变参数列表 | 原 args 不动 | → 供缓冲格式化复用
    vsnprintf(line, sizeof(line), fmt, copy); // 格式化日志到本地行缓冲 | 上限179字符 | → 截断超长行
    va_end(copy);

    /* 去掉行尾换行符，统一由读取接口拼接 */
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
    {
        line[--len] = '\0';
    }

    if (len > 0 && s_lines != NULL)
    {
        portENTER_CRITICAL(&s_mux); // 进入临界区 | 自旋锁 | → 多任务写环形缓冲安全
        char *slot = s_lines + (size_t)s_head * LOG_RING_LINE_LEN;
        memcpy(slot, line, len + 1);
        s_head = (s_head + 1) % LOG_RING_LINES;
        if (s_count < LOG_RING_LINES)
        {
            s_count++;
        }
        portEXIT_CRITICAL(&s_mux); // 退出临界区 | — | → 允许其他任务写入
    }
    return vprintf(fmt, args); // 照常输出串口日志 | 原格式与原参数 | → 保留本地串口调试能力
}

esp_err_t log_ring_install(void)
{
    if (s_installed)
    {
        return ESP_OK;
    }
    s_lines = heap_caps_calloc(LOG_RING_LINES, LOG_RING_LINE_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); // 在 PSRAM 申请环形缓冲 | 60*180B 约10.5KB | → 不占内置 SRAM
    if (s_lines == NULL)
    {
        s_lines = heap_caps_calloc(LOG_RING_LINES, LOG_RING_LINE_LEN, MALLOC_CAP_8BIT); // PSRAM 不可用时回退内部堆 | — | → 兜底
    }
    if (s_lines == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    s_head = 0;
    s_count = 0;
    s_installed = true;
    esp_log_set_vprintf(log_vprintf_hook); // 注册日志钩子 | 回调=包装函数 | → 后续 ESP_LOG 自动入环并出串口
    return ESP_OK;
}

size_t log_ring_copy(char *dst, size_t cap)
{
    if (dst == NULL || cap == 0)
    {
        return 0;
    }
    dst[0] = '\0';
    if (s_lines == NULL)
    {
        return 0;
    }

    size_t used = 0;
    /* 先关中断式复制整个环（最快，<10KB 拷贝约几十微秒），再统一去掉最后一行多余换行 */
    portENTER_CRITICAL(&s_mux);
    int count = s_count;
    int start = (count == LOG_RING_LINES) ? s_head : 0;
    for (int i = 0; i < count; i++)
    {
        const char *src = s_lines + (size_t)((start + i) % LOG_RING_LINES) * LOG_RING_LINE_LEN;
        size_t slen = strlen(src);
        if (used + slen + 2 > cap)
        {
            break;
        }
        memcpy(dst + used, src, slen);
        used += slen;
        dst[used++] = '\n';
    }
    portEXIT_CRITICAL(&s_mux);

    dst[used] = '\0';
    return used;
}

size_t log_ring_max_bytes(void)
{
    return LOG_RING_LINES * LOG_RING_LINE_LEN;
}
