# 系统架构与运行机制

本文说明固件与手机网关如何协作：数据怎么流动、多线程/多任务如何安全共享帧、故障如何自愈、功耗怎么控制。

---

## 1. 总体分工

```text
摄像头 MJPEG ──USB Bulk──▶ ESP32-S3 ──HTTP MJPEG(/stream)──▶ 手机网关 ──HTTP MJPEG(/stream)──▶ 浏览器实时画面
                                          │                      │
                                    (/health 心跳)         ├─ ffmpeg(libx264) → storage/*.mp4（录像/回放）
                                                          └─ onnxruntime YOLOv8n → 中文检测框叠加
```

- **ESP32 固件**：不解析像素、不转码、不做识别。只做“取完整 JPEG → 放进帧槽 → 按请求写出去”，外加心跳、调速和自检。
- **手机网关**：既是 HTTP 客户端（主动拉 ESP32）又是 HTTP 服务端（给浏览器页面、流、回放、接口）。所有“智能”逻辑放在这里，改策略不用重烧固件。
- **浏览器**：HTML 负责结构、CSS 负责外观、JS 负责交互与轮询接口；`<img src="/stream">` 直接吃 MJPEG 流，`<canvas>` 叠检测框，`<video>` 播 MP4 录像。

> 实时预览之所以不走 H.264：MJPEG 延迟低、浏览器 `<img>` 原生支持、无需播放器。H.264 用在**录像存储**，把同样 60 秒录像的体积压缩约 5.8 倍（约 17.4MB → 3.0MB），1GB 可存约 5 小时（MJPEG 只能存约 18 分钟）。

---

## 2. 固件架构（FreeRTOS 多任务）

### 2.1 启动顺序（`main/main.c`）

```text
usb_probe_log_line_levels()  →  GPIO19/20 下拉采样，打印总线是否有上拉电阻（辅助判断摄像头供电/接线）
usb_host_port_install()      →  usb_host_install() + USB 库事件任务（优先级 15）
uvc_camera_install()         →  uvc_host_install()，后台驱动任务（优先级 16）
web_stream_init()            →  3 个 80KB PSRAM 帧槽 + 互斥/条件同步
wifi_link_start()            →  连接 STA（等拿 IP 最多 15s），失败则开 AP
web_server_start()           →  esp_http_server 监听 80，注册 /stream /health /power
uvc_camera_start()           →  camera_task（优先级 13）与 stats_task（优先级 12）
power_mgr_start()            →  power_task（优先级 4）+ TWDT 订阅
```

### 2.2 任务清单

| 任务名 | 所在模块 | 优先级 | 职责 |
|---|---|---|---|
| USB 库事件任务 | `usb_host_port` | 15 | 调用 `usb_host_lib_handle_events`，处理设备插拔与枚举底层事件 |
| UVC 驱动后台任务 | `uvc_camera`（驱动内部创建） | 16 | 处理 UVC 类驱动事件与 URB 回调分发 |
| `camera` | `uvc_camera` | 13 | 等接入 → 打印支持格式 → 按候选格式开流 → 看护流（10s 无帧重开流） |
| `stats` | `uvc_camera` | 12 | 每 10 秒打印接收帧率/字节数/有效帧数 |
| 驱动帧回调 `frame_cb` | `uvc_camera` | 随驱动上下文 | 校验 SOI/EOI、截到 EOI、按抽帧倍数丢弃、发布到 `web_stream` |
| `httpd` | `web_server`（ESP-IDF） | 默认 | 处理 HTTP 请求与路由分发 |
| `stream_task`（每个观看者一个） | `web_server` | 5 | 循环 `web_stream_acquire` 最新帧，`httpd_resp_send_chunk` 写出 multipart 分片 |
| `power` | `power_mgr` | 4 | 每秒采样温度/RSSI/关联状态、决定节能/全速、WiFi 失联重启、喂 TWDT |

### 2.3 帧池并发安全（`web_stream`）

- **空间**：3 个 80KB 帧槽放在 PSRAM（`BSP_WEB_SLOT_COUNT × BSP_WEB_FRAME_MAX`），避免占用紧张的内置 SRAM。
- **写入（生产者）**：`web_stream_publish()` 把 JPEG 拷进一个**无引用占用的空闲槽**，递增序号并广播条件量。如果 3 个槽都在被读者使用，直接放弃本帧（丢帧比阻塞 UVC 回调好得多，否则 USB URB 会积压）。
- **读取（消费者）**：每个观看者的 `stream_task` 记录自己已看的序号 `last_seq`，调用 `web_stream_acquire(&last_seq, ...)` 等待比 `last_seq` 更新的帧。拿到时给该槽**引用计数 +1**，并记录 `last_seq`。
- **去重与只拿最新**：使用计数版本号而不是 FIFO 队列——观看者慢了不会积压延迟，下一次直接拿最新帧，丢掉中间帧。
- **归还**：发送完成调用 `web_stream_release(jpg)`，引用计数 -1，槽位变为可复写。

### 2.4 JPEG 完整性与画面闪烁

模组有两个容易踩的现象（实测定论）：

1. **尾部补零**：JPEG 以 `FF D9` 结束，但模组按 URB 块长度补齐了 0x00，长度最多多出几 KB。因此必须**扫描最后一个 `FF D9`** 截取有效长度，而不是看帧尾 2 字节。
2. **偶发残缺帧**：约 5% 的帧缺少 `FF D9`（USB 传输被截断）。浏览器拿到半张 JPEG 会花屏/闪一下。`frame_cb` 里若找不到 EOI 直接 `return true` 归还缓冲，不发布给任何人。

---

## 3. 手机网关架构（Python / Flask 多线程）

### 3.1 进程内结构

Flask 自带多线程服务器（`threaded=True`），后台常驻 6 个守护线程，所有共享数据都收敛到 `FrameHub` 与 `Recorder` 内部的锁上：

| 后台线程 | 文件与入口 | 周期/触发 | 作用 |
|---|---|---|---|
| 拉流线程 | `core/upstream.py :: upstream_loop` | 阻塞读流，断线 1s 重连 | 解析 multipart，切出 JPEG 调用 `hub.publish` |
| 心跳线程 | `core/health.py :: health_loop` | 每 5s | 请求 `/health`；连续 3 次失败判离线；`frame_age_ms > 15s` 远程重启（60s 冷却） |
| 运动检测线程 | `core/motion.py :: motion_loop` | 每 0.5s | 取最新帧缩放 80×60 灰度，numpy 求平均差分，超 8.0 记为运动 |
| 调速策略线程 | `core/policy.py :: policy_loop` | 每 0.5s | 决定给 ESP32 下发 `full` 还是 `eco` |
| 录像线程 | `core/recorder.py :: Recorder.run` | 30Hz 节拍 | 把 hub 最新帧写入 ffmpeg 管道，每 60s 轮换分段，每 5s 检查 1GB 配额 |
| 检测线程 | `core/detector.py :: Detector.run` | 每 2s | 取最新帧做 YOLOv8n ONNX 推理 + NMS，缓存结果供页面拉取 |

`app.py` 通过 `threading.Thread(..., daemon=True)` 启动它们，Flask 主线程跑 `app.run()`。`stop` 是统一的 `threading.Event`，收到退出信号时各线程可有序退出。

### 3.2 拉流解析细节（`upstream.py`）

- 用 `bytearray` 累积 TCP 分片，偏移量 `consumed` 标记已消费位置；
- 每次找 `\r\n\r\n` 分隔出分片头，用正则取 `Content-Length`，凑够 `header_end + 4 + N` 字节才切出一帧 `bytes(...)`（仅这一处复制）；
- 每轮末尾 `del buf[:consumed]`，避免缓冲无限增长；
- 不做任何多帧时域滤波/平均，保证**画面零拖影**。

### 3.3 变频调速联动（核心联动逻辑）

```text
浏览器连接 /stream ──▶ hub.viewers += 1 ──┐
motion.py 检测到帧差 ≥ 8 ──▶ 更新运动时间 ┤
                                        ▼
                             policy.py（每 0.5s 决策）
          viewers > 0 或 3s 内有运动 ──▶ 请求 full（抽帧 1/1，30fps）
          无人看 且 静止 ≥ 20s     ──▶ 请求 eco （抽帧 1/10，约 3fps）
                                        │
                          GET /power?mode=full|eco
                                        ▼
                    ESP32 power_mgr：更新 s_cmd_eco（与过温保护取 OR）
                                        │
                                apply_power_mode()
                                        ▼
                       uvc_camera_set_throttle(divisor)
                                        │
                         frame_cb 里按计数抽帧（不动分辨率、不停 USB 流）
```

**为什么不直接停流休息**：最初实现过“停流 3 分钟降温”，导致画面中断、回放卡顿。改为**抽帧降速**后画面始终在线，仅帧率下降，录像时间轴也连续，回放不会卡死。

温度保护是滞回的：≥65℃ 强制进入节能（即使有人看），降到 ≤55℃ 才允许退出强制节能（但有人看仍会按策略回全速——如果希望有人看也严格受温度限制，可在 `power_mgr` 里调整优先级）。

---

## 4. 多层可靠性设计（断联与卡死自愈）

设备装在角落长期无人值守时，最怕“WiFi 还在，但画面卡死”。实际跑下来发现 UVC 摄像头偶发几十分钟不回调新帧，因此做了五层互补机制：

| 层级 | 触发条件 | 动作 | 代码位置 |
|---|---|---|---|
| 固件流级看护 | 10 秒无 `frame_cb` 回调 | `uvc_host_stream_close` 后由外层循环重新打开流 | `uvc_camera.c camera_task` |
| 固件级整机重启 | 2 分钟内连续 4 次卡死重开 | `esp_restart()` | `uvc_camera.c camera_task` |
| 固件 WiFi / 任务看门狗 | WiFi 连续 120s 未关联 AP；`power` 任务卡死 5s 未喂狗 | `esp_restart()` / TWDT panic 复位 | `power_mgr.c` + `sdkconfig` |
| 网关远程重启 | `/health` 中 `frame_age_ms > 15000` 且开机 >30s（60s 冷却） | 调 `/power?reboot=1` 让 ESP32 远程复位 | `core/health.py` |
| 网关拉流与页面自愈 | TCP 断流/超时/上游关闭；网关 10s 无新帧 | 网关 1s 后重连拉流；结束观看者生成器让 `<img>` 触发 `onerror` 每秒重试并回收 `viewers` 计数 | `core/upstream.py` / `web/routes.py` / `app.js` |

**观看者计数不泄漏**：以前上游卡住时浏览器连接永不报错退出，`viewers` 会累积到七八路导致永久全速。现在网关 `/stream` 生成器在 10 秒无新帧时主动结束连接，`finally` 里 `hub.add_viewer(-1)`，前端 `onerror` 会重新连接。

---

## 5. 录像队列与回放设计

- **编码方式**：`Recorder` 常驻一个 ffmpeg 子进程，标准输入接收 `image2pipe` 格式的 JPEG，编码为 `libx264 -preset veryfast -crf 28 -threads 2 -pix_fmt yuv420p` 的 MP4（`+faststart`）。
- **为什么不用 ffmpeg 自带 segment 切片**：实测该用法在 Termux 下未按预期时长切分，改成 Python 主循环**计时 60 秒主动关 stdin 收尾并启动下一个 ffmpeg**（确保 moov 写完，文件立刻可播）。
- **时长连续性**：在 3fps 节能阶段，录像循环仍按 30Hz 写帧（重复最新帧），所以 mp4 每段严格约 60 秒，回放不会变速跳跃。
- **环形配额**：2GB 配额的一半（1GB）作为数据上限；每段写满后检查总大小，超限就按修改时间从最旧开始删（连同 `.jpg` 缩略图），正在写的当前段永不删。
- **回放开关与删除解耦**：`playback_enabled` 持久化在 `storage/playback.state`。关闭时 `/playback` 与 `/playback/<name>` 返回 403，但录像、缩略图和删除接口照常工作。
- **YOLO 推理与编码并行**：两者独立线程、互不阻塞。实测在骁龙 710 手机上，Flask + 检测 + 拉流约占 2 核 CPU，ffmpeg 编码约占 1.3 核，总负载约 3.4 核 / 8 核。
