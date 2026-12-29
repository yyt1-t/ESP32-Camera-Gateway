/*
 * ESP32-S3 USB 摄像头（SCF-20U）WiFi 网页推流固件
 *
 * 硬件：ESP32-S3 兼容板（N16R8，16MB Flash + 8MB PSRAM）
 * 接线：摄像头 5V/GND ← 外部 5V（GND 与板子共地）；DM→GPIO19，DP→GPIO20
 * 输出：WiFi（视频流与设备日志均走 WiFi，USB 串口日志仅作烧录调试备用）
 *       板子 HTTP：/stream MJPEG 流、/health 状态、/power 调速与复位、/logs 设备日志
 *
 * 模块分层（component/BSP）：
 *   usb_probe     上电总线电平自检
 *   log_ring      日志环形缓冲（挂钩 ESP_LOG 存内存，/logs 远程读取）
 *   usb_host_port USB Host 基础库安装与事件任务
 *   uvc_camera    UVC 类驱动、摄像头管理、帧统计、卡死看护
 *   web_stream    网页共享帧池（PSRAM 多槽 + 引用计数）
 *   wifi_link     WiFi：STA 连路由器或自建热点
 *   web_server    HTTP 服务：/stream、/health、/power、/logs
 *   power_mgr     功耗/健康管理：低速节能、过温保护、WiFi/任务看门狗
 */

#include "bsp_board.h"
#include "esp_err.h"
#include "esp_log.h"
#include "log_ring.h"
#include "power_mgr.h"
#include "usb_host_port.h"
#include "usb_probe.h"
#include "uvc_camera.h"
#include "web_server.h"
#include "web_stream.h"
#include "wifi_link.h"

/**
 * @brief 应用入口：按流程依次初始化各 BSP 模块并启动摄像头检测与网页画面
 * @returns 无（关键模块初始化失败时打印原因并返回）
 */
void app_main(void)
{
    ESP_LOGI(BSP_LOG_TAG, "====== ESP32-S3 USB 摄像头 + WiFi 推流固件 ======");
    ESP_LOGI(BSP_LOG_TAG, "接线: 外部5V→模组5V/GND(与板子GND共地), DM→GPIO19, DP→GPIO20; 日志经 UART0(CH340) 2000000 输出");

    log_ring_install(); // 安装内存日志环形缓冲 | PSRAM 约11KB | → 设备日志可通过 /logs 走 WiFi 远程读取

    usb_probe_log_line_levels(); // 上电总线电平自检 | GPIO19/20 内部下拉采样 | → 日志直接给出接线结论

    if (usb_host_port_install() != ESP_OK) // 安装 USB Host 栈 | 内部PHY 通过 GPIO19/20 | → 失败则无法继续
    {
        ESP_LOGE(BSP_LOG_TAG, "USB Host 初始化失败，程序停止");
        return;
    }
    if (uvc_camera_install() != ESP_OK) // 安装 UVC 类驱动 | 后台事件任务+接入回调 | → 失败则无法识别摄像头
    {
        ESP_LOGE(BSP_LOG_TAG, "UVC 驱动安装失败，程序停止");
        return;
    }
    /* 画面链路：共享帧池 → WiFi → HTTP 服务（先拿 IP 再启动摄像头任务） */
    if (web_stream_init() != ESP_OK) // 初始化网页帧池 | 3 个 PSRAM 帧槽 | → 失败则网页无画面
    {
        ESP_LOGE(BSP_LOG_TAG, "网页帧池初始化失败，网页画面不可用");
    }
    else
    {
        if (wifi_link_start() != ESP_OK) // 启动 WiFi | STA 或热点模式 | → 失败则无网页访问
        {
            ESP_LOGE(BSP_LOG_TAG, "WiFi 启动失败，网页画面不可用");
        }
        else if (web_server_start() != ESP_OK) // 启动 HTTP 服务 | /stream /health /power | → 失败则无法推流
        {
            ESP_LOGE(BSP_LOG_TAG, "HTTP 服务启动失败，网页画面不可用");
        }
    }

    if (uvc_camera_start() != ESP_OK) // 创建管理与统计任务 | 等接入→开流→出帧 | → 失败则停止
    {
        ESP_LOGE(BSP_LOG_TAG, "摄像头任务启动失败，程序停止");
        return;
    }

    if (power_mgr_start() != ESP_OK) // 启动功耗管理任务 | 节能调速/过温/WiFi看门狗 | → 失败仅少此功能
    {
        ESP_LOGE(BSP_LOG_TAG, "功耗管理任务启动失败，节能/看门狗不可用");
    }

    ESP_LOGI(BSP_LOG_TAG, "初始化完成，等待摄像头接入...");
}
