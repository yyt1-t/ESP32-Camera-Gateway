#include "uvc_camera.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include "bsp_board.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "usb/uvc_host.h"
#include "web_stream.h"

static const char *TAG = BSP_LOG_TAG;

/** 候选视频格式：按优先级依次尝试，均为全速 USB 可承载的 MJPEG 小分辨率 */
typedef struct
{
    unsigned h_res;                     /* 水平分辨率（像素） */
    unsigned v_res;                     /* 垂直分辨率（像素） */
    float fps;                          /* 目标帧率，0 表示用设备默认帧率 */
    enum uvc_host_stream_format format; /* 帧编码格式 */
    const char *name;                   /* 日志显示名 */
} format_choice_t;

static const format_choice_t s_formats[] = {
    /* 按优先级尝试候选分辨率；节能模式通过抽帧降速而不降低分辨率 */
    {640, 480, 0.0f, UVC_VS_FORMAT_MJPEG, "MJPEG 640x480@默认"},
    {480, 320, 0.0f, UVC_VS_FORMAT_MJPEG, "MJPEG 480x320@默认"},
    {320, 240, 0.0f, UVC_VS_FORMAT_MJPEG, "MJPEG 320x240@默认"},
};

/* 跨任务共享状态（回调与任务之间传递） */
static volatile bool s_device_present;    /* 驱动已上报 UVC 设备接入 */
static volatile bool s_stream_active;     /* 视频流正处于接收状态 */
static volatile uint32_t s_frame_count;   /* 本次会话累计帧数 */
static volatile uint32_t s_frame_bytes;   /* 本次会话累计字节数 */
static volatile uint32_t s_jpeg_ok_count; /* 首尾标记完整的 MJPEG 帧数 */
static volatile size_t s_last_frame_len;  /* 最近一帧的字节数 */
static volatile bool s_first_frame_logged;/* 首帧信息是否已打印 */
static volatile bool s_formats_logged;    /* 本次接入的格式列表是否已打印 */
static volatile uint8_t s_dev_addr;       /* 驱动事件给出的 USB 设备地址 */
static volatile uint8_t s_stream_index;   /* 驱动事件给出的 UVC 功能索引 */
static volatile uint32_t s_throttle_div = 1; /* 推流抽帧倍数：1=全速，N=每 N 帧发布 1 帧 */
static uint32_t s_pub_counter;            /* 帧计数，用于节能抽帧 */
static volatile TickType_t s_last_frame_tick; /* 最近一次帧回调的时刻，用于检测视频流卡死 */

/**
 * @brief 帧编码枚举转可读名称
 * @param fmt 视频帧编码枚举值
 * @returns 静态字符串（"MJPEG"/"YUY2"/"H264"/"H265"/"NV12"/"DEFAULT"），未知值返回 "UNKNOWN"
 */
static const char *format_name(enum uvc_host_stream_format fmt)
{
    switch (fmt)
    {
    case UVC_VS_FORMAT_MJPEG:
        return "MJPEG";
    case UVC_VS_FORMAT_YUY2:
        return "YUY2";
    case UVC_VS_FORMAT_H264:
        return "H264";
    case UVC_VS_FORMAT_H265:
        return "H265";
    case UVC_VS_FORMAT_NV12:
        return "NV12";
    case UVC_VS_FORMAT_DEFAULT:
        return "DEFAULT";
    default:
        return "UNKNOWN";
    }
}

/**
 * @brief 从帧格式描述符估算该格式可达到的最高帧率
 * @param f 帧格式描述符条目（interval 单位 100ns）
 * @returns 最高帧率（fps）；区间描述无效时返回 0
 */
static float frame_info_max_fps(const uvc_host_frame_info_t *f)
{
    uint32_t min_interval = 0;

    if (f->interval_type == 0)
    {
        min_interval = f->interval_min;
    }
    else
    {
        for (size_t i = 0; i < CONFIG_UVC_INTERVAL_ARRAY_SIZE; i++)
        {
            if (f->interval[i] != 0 && (min_interval == 0 || f->interval[i] < min_interval))
            {
                min_interval = f->interval[i];
            }
        }
    }
    return (min_interval == 0) ? 0.0f : (10000000.0f / (float)min_interval);
}

/**
 * @brief 读取摄像头帧描述符并逐条打印支持的编码/分辨率/最高帧率
 * @param dev_addr USB 设备地址（来自驱动接入事件）
 * @param uvc_index UVC 功能索引（来自驱动接入事件）
 * @returns 无；读取失败只打印告警
 */
static void print_supported_formats(uint8_t dev_addr, uint8_t uvc_index)
{
    static uvc_host_frame_info_t infos[24]; /* 放 BSS，避免占用任务栈 */
    const size_t capacity = sizeof(infos) / sizeof(infos[0]);
    size_t count = capacity;

    esp_err_t err = uvc_host_get_frame_list(dev_addr, uvc_index, &infos, &count); // 读取帧格式列表 | 设备地址+流索引 | → 列表+条目数
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "读取帧格式列表失败: %s", esp_err_to_name(err));
        return;
    }
    if (count > capacity)
    {
        count = capacity;
    }

    ESP_LOGI(TAG, "摄像头支持 %u 种帧格式:", (unsigned)count);
    for (size_t i = 0; i < count; i++)
    {
        const uvc_host_frame_info_t *f = &infos[i];

        ESP_LOGI(TAG, "  [%u] %s %ux%u 最高 %.1f fps (默认间隔 %" PRIu32 " x100ns)",
                 (unsigned)i, format_name(f->format), f->h_res, f->v_res,
                 frame_info_max_fps(f), f->default_interval);
    }
}

/**
 * @brief 驱动上报 UVC 设备接入时记录地址/索引并打印枚举结果
 * @param event 驱动事件（仅处理 DEVICE_CONNECTED）
 * @param user_ctx 未使用
 * @returns 无
 */
static void driver_event_cb(const uvc_host_driver_event_data_t *event, void *user_ctx)
{
    (void)user_ctx;
    if (event->type == UVC_HOST_DRIVER_EVENT_DEVICE_CONNECTED)
    {
        s_dev_addr = event->device_connected.dev_addr;
        s_stream_index = event->device_connected.uvc_stream_index;
        s_device_present = true;
        ESP_LOGI(TAG, "USB 枚举到 UVC 设备: 地址=%u 流索引=%u 帧格式条目=%u",
                 s_dev_addr, s_stream_index, (unsigned)event->device_connected.frame_info_num);
    }
}

/**
 * @brief 帧回调：校验并截断完整 JPEG，按节能抽帧策略发布到网页共享帧池
 * @param frame 当前帧（data/data_len 仅在回调期间有效）
 * @param user_ctx 未使用
 * @returns true 表示已在回调内处理完，帧缓冲可立即复用
 */
static bool frame_cb(const uvc_host_frame_t *frame, void *user_ctx)
{
    (void)user_ctx;
    s_last_frame_tick = xTaskGetTickCount(); /* 记录帧回调时刻，供卡死看护判断 */
    const uint8_t *d = frame->data;
    const size_t n = frame->data_len;
    size_t jpeg_len = 0;

    /* 完整帧判定：SOI 开头 + 找到 EOI；EOI 后模组按 URB 补的 0 一并截掉 */
    if (n >= 4 && d[0] == 0xFF && d[1] == 0xD8)
    {
        for (size_t i = 2; i + 1 < n; i++)
        {
            if (d[i] == 0xFF && d[i + 1] == 0xD9)
            {
                jpeg_len = i + 2;
                break;
            }
        }
    }

    s_frame_count++;
    if (!s_first_frame_logged && n >= 4)
    {
        s_first_frame_logged = true;
        ESP_LOGI(TAG, "首帧到达: %u 字节, 截取 %u 字节, 头 %02X %02X %02X %02X, 尾4字节 %02X %02X %02X %02X",
                 (unsigned)n, (unsigned)jpeg_len, d[0], d[1], d[2], d[3], d[n - 4], d[n - 3], d[n - 2], d[n - 1]);
    }
    if (jpeg_len == 0)
    {
        /* 偶发传输截断的残帧（缺 EOI）：直接丢弃，避免浏览器解码半张图导致闪烁 */
        return true;
    }

    s_jpeg_ok_count++;
    s_last_frame_len = jpeg_len;
    s_frame_bytes += (uint32_t)jpeg_len;

    /* 节能降速：抽帧倍数 >1 时，每 N 帧只发布 1 帧，其余帧不拷贝也不推 WiFi */
    const uint32_t div = s_throttle_div;
    s_pub_counter++;
    if (div > 1 && (s_pub_counter % div) != 0)
    {
        return true; /* 本帧丢弃（画面仍在，只是帧率降低） */
    }

    web_stream_publish(d, jpeg_len); // 发布最新帧给网页共享槽 | 截到 EOI 的 JPEG | → 无空闲帧槽则跳过本帧
    return true; /* 帧数据已用完，立即归还驱动 */
}

/**
 * @brief 视频流事件回调：断连时恢复日志并关闭流，其余事件只统计打印
 * @param event 流事件（断连/传输错误/缓冲溢出/下溢等）
 * @param user_ctx 未使用
 * @returns 无
 */
static void stream_event_cb(const uvc_host_stream_event_data_t *event, void *user_ctx)
{
    (void)user_ctx;
    switch (event->type)
    {
    case UVC_HOST_DEVICE_DISCONNECTED:
        ESP_LOGW(TAG, "摄像头已断开，回到等待检测状态");
        s_stream_active = false;
        s_device_present = false;
        s_formats_logged = false;
        uvc_host_stream_close(event->device_disconnected.stream_hdl); // 关闭已失效的流 | 事件携带的流句柄 | → 驱动回收端点与缓冲
        break;
    case UVC_HOST_TRANSFER_ERROR:
        ESP_LOGE(TAG, "USB 传输错误: %s", esp_err_to_name(event->transfer_error.error));
        break;
    case UVC_HOST_FRAME_BUFFER_OVERFLOW:
        ESP_LOGW(TAG, "帧缓冲溢出（帧被丢弃），可调大 frame_size");
        break;
    case UVC_HOST_FRAME_BUFFER_UNDERFLOW:
        ESP_LOGW(TAG, "帧缓冲下溢（无空闲缓冲），可增加缓冲数量");
        break;
    default:
        ESP_LOGW(TAG, "未处理的 UVC 事件类型: %d", (int)event->type);
        break;
    }
}

/**
 * @brief 每秒打印接收统计；无摄像头时每 3 秒提示一次接线方法
 * @param arg 未使用
 * @returns 无（任务不退出）
 */
static void stats_task(void *arg)
{
    (void)arg;
    uint32_t last_frames = 0;
    uint32_t last_bytes = 0;
    uint32_t idle_ticks = 0;

    while (1)
    {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (s_stream_active)
        {
            const uint32_t frames = s_frame_count;
            const uint32_t bytes = s_frame_bytes;
            const uint32_t df = frames - last_frames;
            const uint32_t db = bytes - last_bytes;

            ESP_LOGI(TAG, "接收中: %" PRIu32 " 帧/秒 | 最近帧 %u 字节 | 平均 %" PRIu32 " 字节/帧 | 累计 %" PRIu32 " 帧/%" PRIu32 " 字节 | JPEG 标记完整 %" PRIu32,
                     df, (unsigned)s_last_frame_len, (df != 0) ? (db / df) : 0,
                     frames, bytes, s_jpeg_ok_count);
            last_frames = frames;
            last_bytes = bytes;
            idle_ticks = 0;
        }
        else
        {
            last_frames = 0;
            last_bytes = 0;
            if (++idle_ticks % 3 == 0)
            {
                ESP_LOGI(TAG, "等待中: %s", s_device_present
                         ? "设备已枚举，正在协商视频格式"
                         : "未检测到摄像头，请检查 5V/GND 供电、DM→GPIO19、DP→GPIO20 接线");
            }
        }
    }
}

static bool s_ctrl_probed; /* UVC 控制探测是否已执行（每次上电只做一次） */

/**
 * @brief 探测 UVC 控制项并把处理单元工频设为 50Hz（抑制室内灯光频闪条纹）
 * @param hdl 已打开的 UVC 流句柄
 */
static void probe_uvc_controls(uvc_host_stream_hdl_t hdl)
{
    uint8_t cam_id = 0;
    if (uvc_host_stream_find_terminal(hdl, UVC_HOST_ITT_CAMERA, &cam_id) != ESP_OK)
    {
        cam_id = 0;
    }
    ESP_LOGI(TAG, "UVC 控制探测: 摄像机终端 ID=%u", (unsigned)cam_id);

    uint8_t pu_id = 0;
    for (uint8_t uid = 1; uid <= 12; uid++)
    {
        uint32_t mask = 0;
        bool any = false;
        for (uint8_t bit = 0; bit < 24; bit++)
        {
            bool sup = false;
            if (uvc_host_stream_unit_supports_control(hdl, uid, bit, &sup) != ESP_OK)
            {
                break; /* 该单元不存在 */
            }
            if (sup)
            {
                mask |= (1UL << bit);
                any = true;
            }
        }
        if (!any)
        {
            continue;
        }
        ESP_LOGI(TAG, "  单元 %u 控件位: 0x%06" PRIX32, (unsigned)uid, mask);
        if (uid != cam_id && pu_id == 0 && (mask & (1UL << 4)))
        {
            pu_id = uid; /* 处理单元 D4 = Power Line Frequency */
        }
    }

    if (pu_id == 0)
    {
        ESP_LOGW(TAG, "未找到带工频位(D4)的处理单元，无法用 UVC 控件消除灯光频闪条纹");
        return;
    }
    uint8_t cur = 0xFF;
    if (uvc_host_stream_unit_ctrl(hdl, pu_id, 0x05, UVC_HOST_REQ_GET_CUR, &cur, 1) == ESP_OK) // 读工频控制当前值 | 处理单元 pu_id | → 0关 1=50Hz 2=60Hz
    {
        ESP_LOGI(TAG, "处理单元 %u 工频当前值=%u", (unsigned)pu_id, (unsigned)cur);
    }
    uint8_t want = 1; /* 50Hz */
    esp_err_t e = uvc_host_stream_unit_ctrl(hdl, pu_id, 0x05, UVC_HOST_REQ_SET_CUR, &want, 1); // 写入工频 50Hz | selector=0x05 | → 曝光对齐 10ms 倍频
    uint8_t back = 0xFF;
    if (e == ESP_OK && uvc_host_stream_unit_ctrl(hdl, pu_id, 0x05, UVC_HOST_REQ_GET_CUR, &back, 1) == ESP_OK)
    {
        ESP_LOGI(TAG, "工频设置 50Hz %s: 回读=%u", back == 1 ? "成功" : "未生效", (unsigned)back);
    }
    else
    {
        ESP_LOGW(TAG, "工频设置 50Hz 失败: %s", esp_err_to_name(e));
    }
}

/**
 * @brief 摄像头管理任务：等待接入→打印格式→按候选格式开流→断连后重新等待
 * @param arg 未使用
 * @returns 无（任务不退出）
 */
static void camera_task(void *arg)
{
    (void)arg;
    uint32_t stalls = 0; /* 视频流卡死重开次数，短时间多次失败则整机重启 */
    while (1)
    {
        if (!s_device_present)
        {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        /* 设备刚接入：只打印一次它自己声明的全部帧格式 */
        if (!s_formats_logged)
        {
            print_supported_formats(s_dev_addr, s_stream_index);
            s_formats_logged = true;
        }

        bool started = false;
        uvc_host_stream_hdl_t hdl = NULL; /* 当前打开的流句柄（休息停流/恢复用） */
        for (size_t i = 0; i < sizeof(s_formats) / sizeof(s_formats[0]); i++)
        {
            const format_choice_t *f = &s_formats[i];
            const uvc_host_stream_config_t cfg = {
                .event_cb = stream_event_cb,
                .frame_cb = frame_cb,
                .user_ctx = NULL,
                .usb = {
                    .dev_addr = 0, /* 0 = 任意地址 */
                    .vid = UVC_HOST_ANY_VID,
                    .pid = UVC_HOST_ANY_PID,
                    .uvc_stream_index = 0, /* 0 = 第一个可用 UVC 功能 */
                },
                .vs_format = {
                    .h_res = f->h_res,
                    .v_res = f->v_res,
                    .fps = f->fps,
                    .format = f->format,
                },
                .advanced = {
                    .number_of_frame_buffers = 2,         /* 双缓冲，放 PSRAM */
                    .frame_size = 0,                      /* 0 = 用协商得到的最大帧长 */
                    .frame_heap_caps = MALLOC_CAP_SPIRAM, /* 帧缓冲放 PSRAM */
                    .number_of_urbs = 3,                  /* 3 个 URB 覆盖传输间隔 */
                    .urb_size = 10 * 1024,                /* 每个 URB 10KB */
                },
            };

            ESP_LOGI(TAG, "尝试打开视频流: %s", f->name);
            hdl = NULL;
            esp_err_t err = uvc_host_stream_open(&cfg, pdMS_TO_TICKS(BSP_STREAM_OPEN_TIMEOUT_MS), &hdl); // 打开 UVC 视频流 | 格式=f->name 超时3s | → 成功返回流句柄
            if (err != ESP_OK)
            {
                ESP_LOGW(TAG, "  %s 打开失败: %s", f->name, esp_err_to_name(err));
                continue;
            }

            /* 打开成功：读取并打印协商后的真实格式 */
            uvc_host_stream_format_t actual = {0};

            err = uvc_host_stream_format_get(hdl, &actual); // 查询协商后的实际格式 | 句柄=hdl | → 分辨率/帧率/编码
            if (err == ESP_OK)
            {
                ESP_LOGI(TAG, "摄像头打开成功: 实际格式 %s %ux%u @ %.1f fps",
                         format_name(actual.format), actual.h_res, actual.v_res, actual.fps);
            }
            uvc_host_desc_print(hdl); // 打印设备与配置描述符 | 句柄=hdl | → 串口可见 VID/PID/UVC 接口

            /* 复位统计并置位运行标志 */
            s_frame_count = 0;
            s_frame_bytes = 0;
            s_jpeg_ok_count = 0;
            s_last_frame_len = 0;
            s_first_frame_logged = false;
            s_stream_active = true;

            err = uvc_host_stream_start(hdl); // 启动视频流 | 句柄=hdl | → 成功后回调开始出帧
            if (err != ESP_OK)
            {
                ESP_LOGE(TAG, "启动视频流失败: %s", esp_err_to_name(err));
                s_stream_active = false;
                uvc_host_stream_close(hdl); // 释放启动失败的流 | 句柄=hdl | → 回收端点与缓冲
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
            ESP_LOGI(TAG, "视频流已启动: %s（网页 /stream 开始出帧）", f->name);
            if (!s_ctrl_probed)
            {
                s_ctrl_probed = true;
                probe_uvc_controls(hdl); // 探测控制项并设 50Hz 工频 | 句柄=hdl | → 日志给出支持位与回读
            }
            started = true;
            break;
        }

        if (!started)
        {
            ESP_LOGE(TAG, "所有候选格式均打开失败，%d 毫秒后重试", BSP_RECONNECT_DELAY_MS);
            vTaskDelay(pdMS_TO_TICKS(BSP_RECONNECT_DELAY_MS));
            continue;
        }

        /* 流运行期间：等待断连事件或看护画面卡死；10 秒无帧回调就重开流，连续 4 次失败重启整机 */
        s_last_frame_tick = xTaskGetTickCount();
        TickType_t stream_born = xTaskGetTickCount();
        while (s_stream_active)
        {
            const TickType_t now = xTaskGetTickCount();
            if ((now - s_last_frame_tick) > pdMS_TO_TICKS(BSP_CAM_STALL_MS))
            {
                stalls++;
                ESP_LOGE(TAG, "画面卡死: %u 毫秒无帧回调，重开视频流（第 %u 次）", (unsigned)BSP_CAM_STALL_MS, (unsigned)stalls);
                uvc_host_stream_close(hdl); // 关闭卡死流 | 句柄=hdl | → 由外层循环重新打开
                s_stream_active = false;
                if (stalls >= 4)
                {
                    ESP_LOGE(TAG, "视频流连续卡死 %u 次，整机重启恢复", (unsigned)stalls);
                    esp_restart();
                }
                break;
            }
            if ((now - stream_born) > pdMS_TO_TICKS(120000))
            {
                stalls = 0; /* 连续稳定运行 2 分钟，清零卡死计数 */
                stream_born = now;
            }
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}

/**
 * @brief 安装 UVC 主机类驱动（后台任务处理事件，接入时回调 driver_event_cb）
 * @returns ESP_OK 成功；否则返回 uvc_host_install 的错误码
 */
esp_err_t uvc_camera_install(void)
{
    const uvc_host_driver_config_t uvc_config = {
        .driver_task_stack_size = 4 * 1024,
        .driver_task_priority = BSP_UVC_TASK_PRIO,
        .xCoreID = tskNO_AFFINITY,
        .create_background_task = true,
        .event_cb = driver_event_cb,
        .user_ctx = NULL,
    };

    return uvc_host_install(&uvc_config); // 安装 UVC 类驱动 | 后台任务+接入回调 | → 失败则无法识别摄像头
}

/**
 * @brief 创建摄像头管理任务与帧统计打印任务
 * @returns ESP_OK 成功；任一任务创建失败返回 ESP_FAIL
 */
esp_err_t uvc_camera_start(void)
{
    BaseType_t ok = xTaskCreatePinnedToCore(camera_task, "camera", 4096, NULL, BSP_CAMERA_TASK_PRIO, NULL, tskNO_AFFINITY); // 创建摄像头管理任务 | 栈4KB 优先级13 | → 失败返回 ESP_FAIL
    if (ok != pdTRUE)
    {
        return ESP_FAIL;
    }
    ok = xTaskCreatePinnedToCore(stats_task, "stats", 3072, NULL, BSP_STATS_TASK_PRIO, NULL, tskNO_AFFINITY); // 创建统计打印任务 | 栈3KB 优先级12 | → 失败返回 ESP_FAIL
    if (ok != pdTRUE)
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief 设置推流抽帧倍数（节能降速用）：1=全速；N>1 表示每 N 帧只发布 1 帧
 * @param divisor 抽帧倍数，0 或 1 视为全速
 */
void uvc_camera_set_throttle(uint32_t divisor)
{
    s_throttle_div = (divisor == 0) ? 1 : divisor;
}

/**
 * @brief 最近一次摄像头帧回调距现在的毫秒数；尚未收到过帧返回 UINT32_MAX
 */
uint32_t uvc_camera_frame_age_ms(void)
{
    const TickType_t last = s_last_frame_tick;
    if (last == 0)
    {
        return UINT32_MAX;
    }
    return (uint32_t)((xTaskGetTickCount() - last) * portTICK_PERIOD_MS);
}
