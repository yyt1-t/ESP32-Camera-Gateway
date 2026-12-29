#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/** @brief 安装 UVC 主机类驱动（后台事件任务 + 设备接入回调） */
esp_err_t uvc_camera_install(void);

/** @brief 创建摄像头管理任务与帧统计打印任务 */
esp_err_t uvc_camera_start(void);

/**
 * @brief 设置推流抽帧倍数（节能降速用，异步生效）：1=全速；N>1 表示每 N 帧只发布 1 帧
 * @param divisor 抽帧倍数，0 或 1 视为全速
 */
void uvc_camera_set_throttle(uint32_t divisor);

/**
 * @brief 最近一次摄像头帧回调距现在的毫秒数，用于判断画面是否卡死
 * @returns 毫秒；尚未收到过帧返回 UINT32_MAX
 */
uint32_t uvc_camera_frame_age_ms(void);
