#include "power_mgr.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include "bsp_board.h"
#include "driver/temperature_sensor.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "uvc_camera.h"

static const char *TAG = BSP_LOG_TAG;

static volatile bool s_cmd_eco;          /* 网关下发的节能请求（true=静止/无人看，低速） */
static volatile bool s_temp_force_eco;   /* 过温保护强制节能（滞回：>=LIMIT 置位，<=RECOVER 清除） */
static volatile bool s_eff_eco;          /* 当前生效的节能状态 */
static volatile uint32_t s_uptime_s;     /* 开机累计秒数 */
static volatile float s_temp_c = -100.0f;/* 最近芯片温度（摄氏度） */
static volatile int s_rssi;              /* 最近 WiFi RSSI（dBm） */
static volatile bool s_wifi_ok;          /* 最近 WiFi 是否已关联 */
static temperature_sensor_handle_t s_tsens; /* 温度传感器句柄，失败时为 NULL */

/**
 * @brief 每 5 秒采样一次芯片温度与 WiFi 关联状态
 * @param tick 循环计数，用于分频
 */
static void sample_sensors(uint32_t tick)
{
    if ((tick % 5) != 0)
    {
        return;
    }
    if (s_tsens != NULL)
    {
        float c = 0.0f;
        if (temperature_sensor_get_celsius(s_tsens, &c) == ESP_OK) // 读取芯片温度 | 句柄 | → 摄氏度
        {
            s_temp_c = c;
        }
    }
    /* 仅 STA 模式做 WiFi 看门狗；AP 模式不适用 */
    if (BSP_WIFI_STA_SSID[0] != '\0')
    {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) // 查询是否仍关联 AP | 无 | → 成功则记 RSSI
        {
            s_wifi_ok = true;
            s_rssi = ap.rssi;
        }
        else
        {
            s_wifi_ok = false;
        }
    }
    else
    {
        s_wifi_ok = true;
    }
}

/**
 * @brief 根据温度滞回与网关指令计算并应用节能状态，状态变化时通知 uvc_camera 抽帧
 */
static void apply_power_mode(void)
{
    if (s_temp_c > -50.0f)
    {
        if (s_temp_c >= BSP_PWR_TEMP_LIMIT_C)
        {
            s_temp_force_eco = true;
        }
        else if (s_temp_c <= BSP_PWR_TEMP_RECOVER_C)
        {
            s_temp_force_eco = false;
        }
    }
    const bool eff = s_cmd_eco || s_temp_force_eco;
    if (eff != s_eff_eco)
    {
        s_eff_eco = eff;
        uvc_camera_set_throttle(eff ? BSP_PWR_ECO_DIV : 1); // 降速/恢复推流 | 抽帧倍数 | → 立刻生效
        ESP_LOGI(TAG, "推流模式切换: %s（抽帧 1/%u，温度 %.1fC，网关请求=%d，过温=%d）",
                 eff ? "节能低速" : "全速",
                 eff ? (unsigned)BSP_PWR_ECO_DIV : 1u, (double)s_temp_c,
                 (int)s_cmd_eco, (int)s_temp_force_eco);
    }
}

/**
 * @brief 功耗/健康管理任务主循环：喂狗、采样、应用模式、WiFi 掉线超时重启
 * @param arg 未使用
 */
static void power_task(void *arg)
{
    (void)arg;
    (void)esp_task_wdt_add(NULL); // 把本任务挂到 TWDT | 无 | → 卡死超过 5 秒触发复位
    uint32_t tick = 0;
    uint32_t wifi_lost_s = 0;

    while (1)
    {
        (void)esp_task_wdt_reset(); // 喂任务看门狗 | 无 | → 本任务正常心跳

        sample_sensors(tick);
        s_uptime_s++;
        apply_power_mode();

        /* WiFi 断联看门狗：持续无关联超过阈值则整机重启，靠自恢复拉起来 */
        if (!s_wifi_ok)
        {
            wifi_lost_s += 5;
            if (wifi_lost_s >= BSP_PWR_WIFI_LOST_REBOOT_S)
            {
                ESP_LOGE(TAG, "WiFi 连续 %u 秒未连接，看门狗触发整机重启", (unsigned)wifi_lost_s);
                esp_restart();
            }
        }
        else
        {
            wifi_lost_s = 0;
        }

        tick++;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

esp_err_t power_mgr_start(void)
{
    temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(BSP_PWR_TEMP_RANGE_MIN, BSP_PWR_TEMP_RANGE_MAX);

    if (temperature_sensor_install(&cfg, &s_tsens) == ESP_OK) // 安装温度传感器 | -10~80C | → 失败则仅测温不可用
    {
        if (temperature_sensor_enable(s_tsens) != ESP_OK) // 启动测温 | 句柄 | → 失败则放弃测温
        {
            s_tsens = NULL;
        }
    }
    else
    {
        s_tsens = NULL;
    }

    BaseType_t ok = xTaskCreate(power_task, "power_mgr", BSP_PWR_TASK_STACK, NULL, BSP_PWR_TASK_PRIO, NULL); // 建功耗管理任务 | 栈3KB 优先级4 | → 任务每秒轮询
    return (ok == pdTRUE) ? ESP_OK : ESP_FAIL;
}

void power_mgr_set_eco(bool eco)
{
    s_cmd_eco = eco;
}

bool power_mgr_is_eco(void)
{
    return s_eff_eco;
}

uint32_t power_mgr_throttle_div(void)
{
    return s_eff_eco ? BSP_PWR_ECO_DIV : 1;
}

float power_mgr_temp_c(void)
{
    return s_temp_c;
}

int power_mgr_rssi(void)
{
    return s_rssi;
}

bool power_mgr_wifi_ok(void)
{
    return s_wifi_ok;
}

uint32_t power_mgr_uptime_s(void)
{
    return s_uptime_s;
}
