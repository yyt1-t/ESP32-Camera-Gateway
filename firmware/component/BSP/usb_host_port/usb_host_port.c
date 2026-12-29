#include "usb_host_port.h"

#include "bsp_board.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "usb/usb_host.h"

static const char *TAG = BSP_LOG_TAG;

/**
 * @brief USB Host 库事件循环任务：分发系统事件并回收无主设备
 * @param arg 未使用
 * @returns 无（任务不退出）
 */
static void usb_lib_task(void *arg)
{
    (void)arg;
    while (1)
    {
        uint32_t event_flags = 0;

        usb_host_lib_handle_events(portMAX_DELAY, &event_flags); // 阻塞等待 USB 库事件 | 永久等待 | → 事件标志写入 event_flags
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS)
        {
            usb_host_device_free_all(); // 释放无客户端占用的设备 | 无 | → 允许后续重新枚举
        }
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE)
        {
            ESP_LOGI(TAG, "USB 总线已清空，可重新接入摄像头");
        }
    }
}

/**
 * @brief 安装 USB Host 库（内部 PHY，占用 GPIO19/20）并启动事件处理任务
 * @returns ESP_OK 成功；usb_host_install 失败返回其错误码，任务创建失败返回 ESP_FAIL
 */
esp_err_t usb_host_port_install(void)
{
    const usb_host_config_t host_config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
    };
    esp_err_t err = usb_host_install(&host_config); // 安装 USB Host 驱动 | 内部PHY+中断级别1 | → 全局仅可安装一次
    if (err != ESP_OK)
    {
        return err;
    }
    BaseType_t ok = xTaskCreatePinnedToCore(usb_lib_task, "usb_lib", 4096, NULL, BSP_USB_LIB_TASK_PRIO, NULL, tskNO_AFFINITY); // 创建 USB 库事件任务 | 栈4KB 优先级15 | → 失败返回 ESP_FAIL
    if (ok != pdTRUE)
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}
