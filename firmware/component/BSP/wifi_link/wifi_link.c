#include "wifi_link.h"

#include <string.h>

#include "bsp_board.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"

static const char *TAG = BSP_LOG_TAG;
static SemaphoreHandle_t s_ip_sem; /* STA 拿到 IP 时由事件回调释放，供 wifi_link_start 等待 */

/**
 * @brief 拷贝字符串到 WiFi 配置的定长字段：超长截断并保证以 0 结尾
 * @param dst 目标字段（uint8_t 数组）
 * @param cap 目标字段容量（含结尾 0）
 * @param src 源字符串
 * @returns 无
 */
static void copy_str(uint8_t *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);

    if (n >= cap)
    {
        n = cap - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/**
 * @brief STA 模式事件回调：启动即连接、断开自动重连、拿到 IP 后打印访问地址
 * @param arg 未使用；base/id/data 为标准事件参数
 * @returns 无
 */
static void sta_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START)
    {
        esp_wifi_connect(); // 发起连接路由器 | 无 | → 结果经事件回调通知
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
        const wifi_event_sta_disconnected_t *ev = (const wifi_event_sta_disconnected_t *)data;

        ESP_LOGW(TAG, "WiFi 断开(reason=%d)，自动重连中...", ev->reason); /* 201=2.4G 没扫到热点，15=密码/握手超时 */
        esp_wifi_connect(); // 断开后重连 | 无 | → 直到连上路由器
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;

        ESP_LOGI(TAG, "WiFi 已连接: SSID=%s", BSP_WIFI_STA_SSID);
        ESP_LOGI(TAG, "电脑/手机访问: http://" IPSTR "/", IP2STR(&ev->ip_info.ip));
        if (s_ip_sem != NULL)
        {
            xSemaphoreGive(s_ip_sem); // 通知启动流程已拿到 IP | 无 | → 解除 wifi_link_start 等待
        }
    }
}

/**
 * @brief 启动 WiFi：BSP_WIFI_STA_SSID 非空则连路由器（STA），否则自建热点（AP）
 * @returns ESP_OK 启动成功；NVS/事件循环/WiFi 驱动任一初始化失败返回对应错误码
 */
esp_err_t wifi_link_start(void)
{
    esp_err_t err = nvs_flash_init(); // 初始化 NVS | WiFi 校准数据需要 | → 满页或版本变化时先擦除
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        err = nvs_flash_erase();
        if (err == ESP_OK)
        {
            err = nvs_flash_init();
        }
    }
    if (err != ESP_OK)
    {
        return err;
    }

    err = esp_netif_init(); // 初始化网络接口层 | 无 | → 全局只做一次
    if (err != ESP_OK)
    {
        return err;
    }
    err = esp_event_loop_create_default(); // 创建默认事件循环 | 无 | → 承载 WiFi/IP 事件
    if (err != ESP_OK)
    {
        return err;
    }

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();

    err = esp_wifi_init(&init_cfg); // 初始化 WiFi 驱动 | 默认配置 | → 必须在设置模式之前
    if (err != ESP_OK)
    {
        return err;
    }

    if (BSP_WIFI_STA_SSID[0] != '\0')
    {
        esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta(); // 创建 STA 网络接口 | 无 | → 由路由器 DHCP 分配 IP
        if (sta_netif == NULL)
        {
            return ESP_FAIL;
        }
        err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, sta_event_handler, NULL, NULL); // 注册 WiFi 事件 | 任意子事件 | → 处理连接/断开
        if (err == ESP_OK)
        {
            err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, sta_event_handler, NULL, NULL); // 注册 IP 事件 | 拿到地址 | → 打印访问 URL
        }
        if (err != ESP_OK)
        {
            return err;
        }

        wifi_config_t sta_cfg = {0};

        copy_str(sta_cfg.sta.ssid, sizeof(sta_cfg.sta.ssid), BSP_WIFI_STA_SSID);
        copy_str(sta_cfg.sta.password, sizeof(sta_cfg.sta.password), BSP_WIFI_STA_PASS);
        sta_cfg.sta.threshold.authmode = (BSP_WIFI_STA_PASS[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        sta_cfg.sta.pmf_cfg.capable = true;  /* 声明支持 PMF: 手机热点的 WPA3-SAE 必需 */
        sta_cfg.sta.pmf_cfg.required = false; /* 也兼容普通 WPA2 热点 */
        sta_cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH; /* SAE 支持 H2E 与 hunt-and-peck 两种方式 */

        err = esp_wifi_set_mode(WIFI_MODE_STA); // 设为 STA 模式 | 无 | → 作为客户端连路由器
        if (err == ESP_OK)
        {
            err = esp_wifi_set_config(WIFI_IF_STA, &sta_cfg); // 写入 STA 配置 | SSID+密码 | → 供连接时使用
        }
        if (err == ESP_OK)
        {
            s_ip_sem = xSemaphoreCreateBinary(); // 创建“已拿 IP”信号量 | 无 | → 等待连接结果
        }
        if (err == ESP_OK)
        {
            err = esp_wifi_start(); // 启动 WiFi | 无 | → 触发 STA_START 事件开始连接
        }
        if (err == ESP_OK)
        {
            (void)esp_wifi_set_ps(WIFI_PS_NONE); // 关闭 Modem 休眠 | 推流需低延迟 | → 提升 TCP 吞吐
        }
        if (err != ESP_OK)
        {
            return err;
        }
        ESP_LOGI(TAG, "正在连接 WiFi: SSID=%s（等待分配 IP）", BSP_WIFI_STA_SSID);
        if (s_ip_sem != NULL && xSemaphoreTake(s_ip_sem, pdMS_TO_TICKS(BSP_WIFI_STA_TIMEOUT_MS)) != pdTRUE) // 等 IP | 最多15s | → 超时则先继续，后台仍会自动重连
        {
            ESP_LOGW(TAG, "连接 WiFi 超时，后台继续自动重试（确认热点为 2.4GHz、密码正确）");
        }
        return ESP_OK;
    }

    /* 未配置 STA：开热点，手机/电脑直连板子 */
    esp_netif_t *ap_netif = esp_netif_create_default_wifi_ap(); // 创建热点接口 | 无 | → 默认网关 192.168.4.1
    if (ap_netif == NULL)
    {
        return ESP_FAIL;
    }

    wifi_config_t ap_cfg = {0};

    copy_str(ap_cfg.ap.ssid, sizeof(ap_cfg.ap.ssid), BSP_WIFI_AP_SSID);
    copy_str(ap_cfg.ap.password, sizeof(ap_cfg.ap.password), BSP_WIFI_AP_PASS);
    ap_cfg.ap.ssid_len = strlen(BSP_WIFI_AP_SSID);
    ap_cfg.ap.channel = BSP_WIFI_AP_CHANNEL;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;

    err = esp_wifi_set_mode(WIFI_MODE_AP); // 设为热点模式 | 无 | → 板子自己做 AP
    if (err == ESP_OK)
    {
        err = esp_wifi_set_config(WIFI_IF_AP, &ap_cfg); // 写入热点配置 | SSID+密码+信道 | → 供广播使用
    }
    if (err == ESP_OK)
    {
        err = esp_wifi_start(); // 启动 WiFi | 无 | → 热点开始广播
    }
    if (err != ESP_OK)
    {
        return err;
    }
    (void)esp_wifi_set_max_tx_power(34); // 限最大发射功率 | 34=8dBm | → 压低 WiFi 峰值电流，防 USB 端口掉电

    esp_netif_ip_info_t ip = {0};

    err = esp_netif_get_ip_info(ap_netif, &ip); // 读取热点 IP | 热点接口 | → 打印访问地址
    if (err != ESP_OK)
    {
        return err;
    }
    ESP_LOGI(TAG, "WiFi 热点已开启: SSID=%s 密码=%s", BSP_WIFI_AP_SSID, BSP_WIFI_AP_PASS);
    ESP_LOGI(TAG, "手机/电脑连上该热点后访问: http://" IPSTR "/", IP2STR(&ip.ip));
    return ESP_OK;
}
