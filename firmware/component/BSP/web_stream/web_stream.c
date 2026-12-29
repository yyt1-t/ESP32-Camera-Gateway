#include "web_stream.h"

#include <string.h>

#include "bsp_board.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* 帧槽：data 固定指向 PSRAM 缓冲；refs 为正在读取该槽的浏览者数量 */
typedef struct
{
    uint8_t *data;
    size_t len;
    int refs;
} web_slot_t;

static web_slot_t s_slots[BSP_WEB_SLOT_COUNT]; /* 3 个帧槽，内容由 publish 拷入 */
static int s_latest = -1;                      /* 最新帧所在槽下标，-1 表示还没有帧 */
static uint32_t s_seq;                         /* 帧序号：每发布一帧加 1，供浏览者判断新帧 */
static SemaphoreHandle_t s_lock;               /* 保护 s_slots/s_latest/s_seq 的互斥锁 */

/**
 * @brief 初始化网页共享帧池：互斥锁 + 3 个 PSRAM 帧槽
 * @returns ESP_OK 成功；锁或任一帧槽分配失败返回 ESP_ERR_NO_MEM
 */
esp_err_t web_stream_init(void)
{
    s_lock = xSemaphoreCreateMutex(); // 创建互斥锁 | 无 | → 保护帧槽与序号
    if (s_lock == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < BSP_WEB_SLOT_COUNT; i++)
    {
        s_slots[i].data = heap_caps_malloc(BSP_WEB_FRAME_MAX, MALLOC_CAP_SPIRAM); // 帧槽放 PSRAM | 80KB | → 失败则整体失败
        if (s_slots[i].data == NULL)
        {
            return ESP_ERR_NO_MEM;
        }
        s_slots[i].len = 0;
        s_slots[i].refs = 0;
    }
    s_latest = -1;
    s_seq = 0;
    return ESP_OK;
}

/**
 * @brief 发布最新一帧 JPEG：拷入空闲帧槽并替换最新帧，旧帧若无人引用即被复写
 * @param jpeg 帧数据起始地址（仅在调用期间被读取）
 * @param len  JPEG 字节数；为 0 或超过 BSP_WEB_FRAME_MAX 时直接丢弃
 * @returns 无
 */
void web_stream_publish(const uint8_t *jpeg, size_t len)
{
    if (s_lock == NULL || jpeg == NULL || len == 0 || len > BSP_WEB_FRAME_MAX)
    {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY); // 进入临界区 | 等锁 | → 保护槽状态
    int free_idx = -1;

    for (int i = 0; i < BSP_WEB_SLOT_COUNT; i++)
    {
        if (i != s_latest && s_slots[i].refs == 0)
        {
            free_idx = i;
            break;
        }
    }
    if (free_idx >= 0)
    {
        memcpy(s_slots[free_idx].data, jpeg, len);
        s_slots[free_idx].len = len;
        s_latest = free_idx;
        s_seq++;
    }
    xSemaphoreGive(s_lock); // 离开临界区 | 无 | → 唤醒等锁任务
}

/**
 * @brief 等待并占用一帧新画面：直到帧序号变化或超时，返回的指针在 release 前有效
 * @param last_seq 浏览者上次已发送的帧序号（入参/出参，返回时更新为新序号）
 * @param jpeg     输出的帧数据指针（成功时有效）
 * @param len      输出的 JPEG 字节数（成功时有效）
 * @param timeout_ms 最长等待时间（毫秒）
 * @returns true 拿到新帧需调用 web_stream_release；false 超时无新帧
 */
bool web_stream_acquire(uint32_t *last_seq, const uint8_t **jpeg, size_t *len, uint32_t timeout_ms)
{
    if (s_lock == NULL)
    {
        return false;
    }
    const TickType_t start = xTaskGetTickCount();
    const TickType_t wait_ticks = pdMS_TO_TICKS(timeout_ms);

    while (1)
    {
        xSemaphoreTake(s_lock, portMAX_DELAY); // 进入临界区 | 等锁 | → 读最新帧状态
        if (s_latest >= 0 && s_seq != *last_seq)
        {
            web_slot_t *sl = &s_slots[s_latest];

            sl->refs++;
            *jpeg = sl->data;
            *len = sl->len;
            *last_seq = s_seq;
            xSemaphoreGive(s_lock); // 离开临界区 | 无 | → 允许发布继续
            return true;
        }
        xSemaphoreGive(s_lock);
        if ((xTaskGetTickCount() - start) >= wait_ticks)
        {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

/**
 * @brief 归还帧槽引用：浏览者发送完一帧后调用，引用归零的槽可被 publish 复写
 * @param jpeg web_stream_acquire 返回的帧指针
 * @returns 无
 */
void web_stream_release(const uint8_t *jpeg)
{
    if (s_lock == NULL || jpeg == NULL)
    {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY); // 进入临界区 | 等锁 | → 递减引用计数
    for (int i = 0; i < BSP_WEB_SLOT_COUNT; i++)
    {
        if (s_slots[i].data == jpeg && s_slots[i].refs > 0)
        {
            s_slots[i].refs--;
            break;
        }
    }
    xSemaphoreGive(s_lock);
}
