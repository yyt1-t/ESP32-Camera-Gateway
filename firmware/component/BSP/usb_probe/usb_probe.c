#include "usb_probe.h"

#include "bsp_board.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = BSP_LOG_TAG;

/**
 * @brief 上电时采样 GPIO19(DM)/GPIO20(DP) 静态电平并打印总线判定结论
 * @returns 无；结果写入日志（DP=1 且 DM=0 表示总线上挂有全速设备）
 */
void usb_probe_log_line_levels(void)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << BSP_USB_DM_GPIO) | (1ULL << BSP_USB_DP_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE, /* 开内部下拉: 只有外部真有上拉时 DP 才能读到 1 */
        .intr_type = GPIO_INTR_DISABLE,
    };

    (void)gpio_config(&cfg); // 设为带内部下拉的输入 | 两引脚位掩码 | → 滤除悬空残留电荷
    vTaskDelay(pdMS_TO_TICKS(20));
    const int dm = gpio_get_level(BSP_USB_DM_GPIO);
    const int dp = gpio_get_level(BSP_USB_DP_GPIO);
    const char *hint = "总线上无设备(引脚悬空): 检查摄像头 5V/GND 供电与 DM/DP 接线";

    if (dp == 1 && dm == 0)
    {
        hint = "DP 被外部上拉: 总线上有全速设备，接线方向正确";
    }
    else if (dp == 1 && dm == 1)
    {
        hint = "DP/DM 同时为高: 可能短路或接错线";
    }
    else if (dp == 0 && dm == 1)
    {
        hint = "仅 DM 为高: DM/DP 可能接反 (DP 应接 GPIO20)";
    }
    ESP_LOGI(TAG, "USB 总线静态电平: DP(GPIO20)=%d DM(GPIO19)=%d → %s", dp, dm, hint);
}
