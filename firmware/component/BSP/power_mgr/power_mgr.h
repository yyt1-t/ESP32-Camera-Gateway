#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/**
 * @brief 启动功耗/健康管理任务（低速节能推流、过温保护、WiFi 断联重启、任务看门狗喂狗）
 * @returns ESP_OK 成功；建任务失败返回 ESP_FAIL
 */
esp_err_t power_mgr_start(void);

/**
 * @brief 接收网关下发的运行模式：true=节能低速推流（静止/无人查看），false=全速推流（有人查看/有运动）
 * @param eco 是否请求节能降速；实际是否节能还受过温保护影响
 */
void power_mgr_set_eco(bool eco);

/** @brief 当前实际是否处于节能低速（含过温强制节能） */
bool power_mgr_is_eco(void);

/** @brief 当前实际抽帧倍数：1=全速，BSP_PWR_ECO_DIV=节能低速 */
uint32_t power_mgr_throttle_div(void);

/** @brief 最近一次采样的芯片温度（摄氏度，读不到返回 -100） */
float power_mgr_temp_c(void);

/** @brief 最近一次采样的 WiFi 信号强度（dBm，未关联返回 0） */
int power_mgr_rssi(void);

/** @brief 最近一次采样 WiFi 是否已关联 AP */
bool power_mgr_wifi_ok(void);

/** @brief 开机以来的秒数 */
uint32_t power_mgr_uptime_s(void);
