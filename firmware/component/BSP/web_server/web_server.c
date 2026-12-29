#include "web_server.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bsp_board.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "log_ring.h"
#include "power_mgr.h"
#include "uvc_camera.h"
#include "web_stream.h"

static const char *TAG = BSP_LOG_TAG;

/**
 * @brief 单个浏览者的推流任务：循环取最新帧并以 multipart 分段写到该连接
 * @param arg 异步请求句柄（httpd_req_t*，由 httpd_req_async_handler_begin 取得）
 * @returns 无（连接断开后自行结束并删除任务）
 */
static void stream_task(void *arg)
{
    httpd_req_t *req = (httpd_req_t *)arg;
    uint32_t last_seq = 0;
    char part_hdr[128];

    httpd_resp_set_type(req, "multipart/x-mixed-replace; boundary=frame"); // MJPEG 流类型 | 分段边界 frame | → 浏览器持续替换画面
    httpd_resp_set_hdr(req, "Cache-Control", "no-store"); // 禁止缓存 | 无 | → 防止浏览器缓存旧帧

    while (1)
    {
        const uint8_t *jpg = NULL;
        size_t len = 0;

        if (!web_stream_acquire(&last_seq, &jpg, &len, 2000)) // 等一帧新画面 | 最多2s | → 超时继续等
        {
            continue;
        }
        const int hlen = snprintf(part_hdr, sizeof(part_hdr), "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n", (unsigned)len);
        esp_err_t err = httpd_resp_send_chunk(req, part_hdr, hlen); // 写分段头 | 边界+类型+长度 | → 失败说明浏览器已断开
        if (err == ESP_OK)
        {
            err = httpd_resp_send_chunk(req, (const char *)jpg, len); // 写 JPEG 数据 | 本帧字节 | → 失败同上
        }
        if (err == ESP_OK)
        {
            err = httpd_resp_send_chunk(req, "\r\n", 2); // 写分段结尾 | 空行 | → 分隔下一帧
        }
        web_stream_release(jpg); // 归还帧槽引用 | 帧指针 | → 允许生产者复写该槽
        if (err != ESP_OK)
        {
            break;
        }
    }
    httpd_req_async_handler_complete(req); // 结束异步请求 | 异步句柄 | → 释放连接槽位
    vTaskDelete(NULL);
}

/**
 * @brief /stream 处理器：把请求转为异步句柄后交给自己任务推流，不占 httpd 主任务
 * @param req HTTP 请求
 * @returns ESP_OK 已接手（推流在独立任务中继续）；失败返回错误码
 */
static esp_err_t stream_handler(httpd_req_t *req)
{
    httpd_req_t *async_req = NULL;
    esp_err_t err = httpd_req_async_handler_begin(req, &async_req); // 转异步句柄 | 原请求 | → 释放 httpd 主任务

    if (err != ESP_OK)
    {
        return err;
    }
    if (xTaskCreate(stream_task, "mjpeg_tx", BSP_WEB_STREAM_TASK_STACK, async_req, BSP_WEB_STREAM_TASK_PRIO, NULL) != pdTRUE) // 每客户端一个推流任务 | 栈4KB 优先级5 | → 失败需收尾
    {
        httpd_req_async_handler_complete(async_req);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief /health 处理器：返回运行状态 JSON（供手机网关心跳轮询/调速决策/卡死检测）
 * @param req HTTP 请求
 * @returns httpd_resp_send 的返回值
 */
static esp_err_t health_handler(httpd_req_t *req)
{
    char buf[224];
    const bool eco = power_mgr_is_eco();
    const uint32_t div = power_mgr_throttle_div();
    const int n = snprintf(buf, sizeof(buf),
                           "{\"state\":\"%s\",\"divisor\":%" PRIu32 ",\"target_fps\":%d,"
                           "\"uptime_s\":%" PRIu32 ",\"temp_c\":%.1f,\"wifi\":%s,\"rssi\":%d,"
                           "\"frame_age_ms\":%" PRIu32 "}",
                           eco ? "eco" : "full", div, (int)(30 / (div ? div : 1)),
                           power_mgr_uptime_s(), (double)power_mgr_temp_c(),
                           power_mgr_wifi_ok() ? "true" : "false", power_mgr_rssi(),
                           uvc_camera_frame_age_ms()); // 拼装状态 JSON | 模式/抽帧/温度/信号/帧龄 | → 供网关解析
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, n); // 返回状态 JSON | 长度 n | → 心跳响应
}

/**
 * @brief /logs 处理器：通过 WiFi 返回设备最近日志文本（供手机网关/网页远程查看，无需接串口）
 * @param req HTTP 请求
 * @returns httpd_resp_send 的返回值
 */
static esp_err_t logs_handler(httpd_req_t *req)
{
    const size_t cap = log_ring_max_bytes();
    char *buf = (char *)malloc(cap + 1); // 在堆上分配日志输出缓冲 | 约11KB | → 不占 httpd 栈空间
    if (buf == NULL)
    {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    }
    const size_t n = log_ring_copy(buf, cap); // 复制环形日志文本 | 容量 cap | → 写入字节数
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const esp_err_t err = httpd_resp_send(req, buf, (ssize_t)n); // 发送日志纯文本 | 长度 n | → 手机端直接显示
    free(buf);
    return err;
}

/**
 * @brief 延迟复位任务：先让 /power?reboot=1 的响应回到网关，再重启整机
 * @param arg 未使用
 */
static void reboot_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

/**
 * @brief /power 处理器：切换全速/节能低速推流（?mode=eco|full 或 ?eco=1|0），?reboot=1 远程重启
 * @param req HTTP 请求
 * @returns httpd_resp_send 的返回值
 */
static esp_err_t power_handler(httpd_req_t *req)
{
    char query[64] = {0};
    char param[16] = {0};
    bool reboot = false;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK)
    {
        if (httpd_query_key_value(query, "mode", param, sizeof(param)) == ESP_OK)
        {
            power_mgr_set_eco(strcmp(param, "eco") == 0); // 切换推流模式 | eco=低速 full=全速 | → 1 秒内生效
        }
        else if (httpd_query_key_value(query, "eco", param, sizeof(param)) == ESP_OK)
        {
            power_mgr_set_eco(atoi(param) != 0); // 兼容 eco=1/0 写法 | 1=低速 | → 1 秒内生效
        }
        if (httpd_query_key_value(query, "reboot", param, sizeof(param)) == ESP_OK)
        {
            reboot = atoi(param) != 0; // 远程重启标记 | 1=500ms 后复位 | → 供网关卡死自愈
        }
    }

    char buf[96];
    const int n = snprintf(buf, sizeof(buf), "{\"ok\":true,\"state\":\"%s\",\"target_fps\":%d,\"reboot\":%s}",
                           power_mgr_is_eco() ? "eco" : "full",
                           power_mgr_is_eco() ? (int)(30 / power_mgr_throttle_div()) : 30,
                           reboot ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const esp_err_t err = httpd_resp_send(req, buf, n);
    if (reboot)
    {
        xTaskCreate(reboot_task, "reboot", 2048, NULL, 5, NULL); // 延迟 500ms 复位 | 栈2KB | → 响应先发回
    }
    return err;
}

/**
 * @brief 启动 HTTP 服务并注册 /stream（MJPEG 流）、/health（状态）、/power（控制）三个路由
 * @returns ESP_OK 成功；httpd_start 失败返回其错误码
 */
esp_err_t web_server_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    config.server_port = BSP_HTTP_PORT;
    config.stack_size = 8192;     /* httpd 主任务栈加大，容纳 TCP 数据块缓冲 */
    config.max_open_sockets = 6;  /* 1 个网页请求 + 多路 /stream 并发连接 */
    config.lru_purge_enable = true; /* 客户端异常断开时回收最旧连接 */

    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &config); // 启动 HTTP 服务 | 端口80 栈8KB 6连接 | → 拿到服务句柄

    if (err != ESP_OK)
    {
        return err;
    }
    const httpd_uri_t stream_uri = {
        .uri = "/stream",
        .method = HTTP_GET,
        .handler = stream_handler,
        .user_ctx = NULL,
    };
    const httpd_uri_t health_uri = {
        .uri = "/health",
        .method = HTTP_GET,
        .handler = health_handler,
        .user_ctx = NULL,
    };
    const httpd_uri_t power_uri = {
        .uri = "/power",
        .method = HTTP_GET,
        .handler = power_handler,
        .user_ctx = NULL,
    };
    const httpd_uri_t logs_uri = {
        .uri = "/logs",
        .method = HTTP_GET,
        .handler = logs_handler,
        .user_ctx = NULL,
    };

    err = httpd_register_uri_handler(server, &stream_uri); // 注册 MJPEG 路由 | GET /stream | → 浏览器拉流
    if (err == ESP_OK)
    {
        err = httpd_register_uri_handler(server, &health_uri); // 注册状态路由 | GET /health | → 网关判在线/调速/卡死检测
    }
    if (err == ESP_OK)
    {
        err = httpd_register_uri_handler(server, &power_uri); // 注册控制路由 | GET /power | → 切换全速/节能、远程重启
    }
    if (err == ESP_OK)
    {
        err = httpd_register_uri_handler(server, &logs_uri); // 注册日志路由 | GET /logs | → WiFi 远程读设备日志
    }
    if (err != ESP_OK)
    {
        return err;
    }
    ESP_LOGI(TAG, "网页服务已启动: GET /stream MJPEG 流, GET /health 状态, GET /power 控制, GET /logs 日志（端口 %d）", BSP_HTTP_PORT);
    return ESP_OK;
}
