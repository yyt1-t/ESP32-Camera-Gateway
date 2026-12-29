#pragma once

#include "driver/gpio.h"

/* ESP32-S3 USB 摄像头板级定义：引脚、缓冲区与任务参数集中在此处 */

#define BSP_LOG_TAG            "UVC检测"        /* 统一日志 TAG，与说明文档保持一致 */

/* USB OTG 引脚：摄像头 DM→GPIO19，DP→GPIO20 */
#define BSP_USB_DM_GPIO        GPIO_NUM_19      /* USB OTG D-（摄像头 DM） */
#define BSP_USB_DP_GPIO        GPIO_NUM_20      /* USB OTG D+（摄像头 DP） */

/* 任务优先级：UVC 驱动需高于 USB 库任务 */
#define BSP_USB_LIB_TASK_PRIO    15             /* USB Host 库事件任务 */
#define BSP_UVC_TASK_PRIO        16             /* UVC 驱动后台任务 */
#define BSP_CAMERA_TASK_PRIO     13             /* 摄像头管理任务 */
#define BSP_STATS_TASK_PRIO      12             /* 帧统计打印任务 */

/* 摄像头开流参数 */
#define BSP_STREAM_OPEN_TIMEOUT_MS 3000         /* 打开视频流单次超时（毫秒） */
#define BSP_RECONNECT_DELAY_MS     2000         /* 候选格式全失败后的重试间隔（毫秒） */
#define BSP_CAM_STALL_MS           10000        /* 视频流连续无帧回调超过该值视为卡死，重开流恢复 */

/* WiFi 网页画面：留空 STA 则板子自建热点，手机/电脑直连即可看 */
#define BSP_WIFI_STA_SSID       "YOUR_WIFI_SSID"        /* 路由器/手机热点 WiFi 名（2.4GHz）；填了就走 STA 模式 */
#define BSP_WIFI_STA_PASS       "YOUR_WIFI_PASSWORD"      /* WiFi 密码 */
#define BSP_WIFI_AP_SSID        "ESP32-S3-CAM"  /* 热点 SSID（STA 留空时启用） */
#define BSP_WIFI_AP_PASS        "12345678"      /* 热点密码，WPA2 至少 8 位 */
#define BSP_WIFI_AP_CHANNEL     1               /* 热点信道 1~13 */
#define BSP_WIFI_STA_TIMEOUT_MS 15000           /* STA 等路由器分配 IP 的最长时间（毫秒） */

/* 网页服务与共享帧池 */
#define BSP_HTTP_PORT           80              /* HTTP 端口，浏览器访问 http://<IP>/ */
#define BSP_WEB_FRAME_MAX       (80 * 1024)     /* 网页共享帧槽大小：单帧 JPEG 上限 */
#define BSP_WEB_SLOT_COUNT      3               /* 帧槽数量：最新帧 + 多个浏览者并发读取 */
#define BSP_WEB_STREAM_TASK_PRIO  5             /* 每个浏览者的 MJPEG 推流任务优先级 */
#define BSP_WEB_STREAM_TASK_STACK 4096          /* 每个浏览者的 MJPEG 推流任务栈大小 */

/* 功耗/健康管理（power_mgr）：低速节能推流 + 过温保护 + WiFi 看门狗
 * 思路：不停止画面，只在静止/无人看时按 BSP_PWR_ECO_DIV 抽帧降速（约 3fps），
 * 有人观看或画面运动（由手机网关通知）时恢复全速；芯片过温也强制降速。 */
#define BSP_PWR_TASK_PRIO          4            /* 功耗管理任务优先级（低于推流） */
#define BSP_PWR_TASK_STACK         3072         /* 功耗管理任务栈大小 */
#define BSP_PWR_ECO_DIV            10           /* 节能抽帧倍数：每 10 帧发布 1 帧（约 3fps） */
#define BSP_PWR_TEMP_LIMIT_C       65.0f        /* 芯片温度保护阈值（摄氏度），超过强制节能 */
#define BSP_PWR_TEMP_RECOVER_C     55.0f        /* 温度回落到该值以下解除强制节能 */
#define BSP_PWR_WIFI_LOST_REBOOT_S 120          /* 连续无 WiFi 连接超过该秒数则整机重启 */
#define BSP_PWR_TEMP_RANGE_MIN     (-10)        /* 温度传感器量程下限（摄氏度） */
#define BSP_PWR_TEMP_RANGE_MAX     80           /* 温度传感器量程上限（摄氏度） */
