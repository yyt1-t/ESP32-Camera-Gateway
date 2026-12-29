# 代码总结与导读

这份文档按“文件 → 关键函数 → 修改指南”的方式总结两端代码，方便在 GitHub 上对照阅读或二次开发。

---

## 1. 固件端（`firmware/`，ESP-IDF + FreeRTOS，C 语言）

### 1.1 文件总览

| 文件路径 | 职责与内容总结 |
|---|---|
| `CMakeLists.txt` | 顶层工程：注册 `component` 为组件目录，关闭 ccache（避免路径含中文时报编码错误），项目名 `esp32_camera_gateway` |
| `sdkconfig.defaults` | 关键默认配置：16MB Flash、Octal PSRAM、串口 2Mbps 日志、TCP 窗口 32KB、TWDT panic、USB 控制传输 3000B |
| `main/main.c` | 应用入口（约 80 行），只按顺序调用各模块 init，不含具体业务逻辑 |
| `main/idf_component.yml` | 声明外部组件依赖 `espressif/usb_host_uvc ^2.2.0`（IDF 组件管理器自动下载） |
| `component/BSP/CMakeLists.txt` | 注册 7 个 BSP 源码目录和头文件目录，声明依赖（WiFi、HTTP Server、PSRAM、温度传感器、UVC 等）并启用 `-O3` |
| `component/BSP/board/bsp_board.h` | **全局参数集中地**：USB 引脚、任务优先级、WiFi STA/AP 配置、HTTP 端口、帧槽大小/数量、节能抽帧与温度阈值 |
| `component/BSP/usb_probe/usb_probe.c` | 在 USB Host 初始化之前把 GPIO19/20 设为内部下拉输入并采样电平，判断数据线是否悬空（排除接线/供电问题） |
| `component/BSP/usb_host_port/usb_host_port.c` | 安装 USB Host 库、创建 USB 库事件处理任务 |
| `component/BSP/uvc_camera/uvc_camera.c` | 核心采集模块：UVC 驱动安装、枚举格式打印、候选分辨率开流、帧回调过滤/抽帧、卡死看护、UVC 控件探测 |
| `component/BSP/web_stream/web_stream.c` | PSRAM 多帧槽 + 引用计数 + 序号通知，解决“一个生产者多个消费者”且不积压延迟 |
| `component/BSP/wifi_link/wifi_link.c` | WiFi STA/AP 初始化、事件回调、等待拿 IP 信号量、关闭省电（`WIFI_PS_NONE`）、8dBm 发射功率、WPA3 SAE 兼容 |
| `component/BSP/web_server/web_server.c` | `esp_http_server` 服务：异步流响应 `/stream`、心跳 `/health`、调速与重启 `/power` |
| `component/BSP/log_ring/log_ring.c` | `esp_log_set_vprintf` 钩子把日志同时写入 PSRAM 60 行环形缓冲，供 `/logs` 通过 WiFi 读取（串口输出仍保留） |
| `component/BSP/power_mgr/power_mgr.c` | 芯片温度传感器采样、WiFi RSSI/连接状态采样、节能与过温仲裁、TWDT 喂狗、WiFi 断联重启 |

### 1.2 关键函数索引

**`main/main.c`**

- `app_main()`：应用入口，初始化顺序为 `usb_probe` → `usb_host_port` → `uvc_camera_install` → `web_stream_init` → `wifi_link_start` → `web_server_start` → `uvc_camera_start` → `power_mgr_start`。

**`uvc_camera/uvc_camera.c`**

- `frame_cb(frame, user_ctx)`：UVC 每帧回调。检查 `0xFF 0xD8`（SOI）和 `0xFF 0xD9`（EOI）；不完整帧直接丢弃；有效帧长截到最后一个 EOI；按 `s_throttle_div` 抽帧；调 `web_stream_publish()` 发布，更新帧龄 `s_last_frame_tick`。
- `camera_task(arg)`：管理状态循环。设备接入后依次尝试 `s_formats`（640×480 / 480×320 / 320×240，fps=0 用默认）打开流并启动；流运行中每 200ms 检查帧龄，超过 `BSP_CAM_STALL_MS`（10s）关流重开，2 分钟内达 4 次则整机重启。
- `driver_event_cb(event, user_ctx)` / `stream_event_cb(event, user_ctx)`：处理摄像头接入/断开与流事件，维护 `s_device_present`、`s_stream_active` 等标志。
- `uvc_camera_set_throttle(divisor)`：设置抽帧倍数（由 `power_mgr` 调用）。
- `uvc_camera_frame_age_ms()`：返回距上次帧回调的毫秒数（供 `/health` 输出给网关看门狗使用）。

**`web_stream/web_stream.c`**

- `web_stream_init()`：从 PSRAM 申请 3 个帧槽缓冲，创建锁与信号量/通知量。
- `web_stream_publish(jpeg, len)`：找一个引用计数为 0 的空闲槽写入，递增全局序号；无空闲槽则直接丢帧返回。
- `web_stream_acquire(last_seq, &jpeg, &len, timeout_ms)`：等待序号大于 `*last_seq` 的帧；找到后引用计数 +1 并返回帧指针，把新序号写回 `*last_seq`。
- `web_stream_release(jpeg)`：按帧指针反查槽位，引用计数 -1。

**`web_server/web_server.c`**

- `stream_handler(req)`：将 HTTP 请求异步转为长连接（`httpd_req_async_handler_begin`），创建独立的 `stream_task` 后立刻返回。
- `stream_task(arg)`：循环等待新帧 → 写 `--frame` 头 + JPEG 数据分片 → `web_stream_release`；写失败（客户端断开）时退出并释放请求上下文。
- `health_handler(req)`：拼装并返回状态 JSON（运行模式、目标帧率、运行时长、温度、WiFi 状态、RSSI、帧龄）。
- `power_handler(req)`：解析查询参数：`mode=full|eco` 调 `power_mgr_set_eco()`；`reboot=1` 创建一次性小任务延迟 500ms 后 `esp_restart()`。
- `web_server_start()`：启动 httpd，注册 `/stream`、`/health`、`/power`、`/logs` 四个 URI handler。

**`power_mgr/power_mgr.c`**

- `power_task(arg)`：每秒循环：采温度/RSSI → `apply_power_mode()`（`eco = 网关请求eco || 过温强制eco`）→ 喂 TWDT → 检查 WiFi 失联计时（≥120s 调 `esp_restart()`）。
- `apply_power_mode()`：状态变化或首次生效时调用 `uvc_camera_set_throttle(eff ? BSP_PWR_ECO_DIV : 1)`，并打印切换日志。
- `sample_sensors(tick)`：驱动 ESP32-S3 内部温度传感器读取温度，调用 WiFi STA 信息接口获取 RSSI 与连接状态。

**其余小模块**

- `usb_probe.c :: usb_probe_log_line_levels()`：输出 `DP(GPIO20)=x DM(GPIO19)=x` 判断总线电平。两个都是 0 说明 USB 摄像头根本没供电或没接上线。
- `usb_host_port.c :: usb_host_port_install()`：配置 `usb_host_install` 参数并创建优先级 15 的事件任务。
- `wifi_link.c :: wifi_link_start()`：配置 STA（含 WPA3 PMF `capable=true/required=false`、`sae_pwe_h2e`）或 AP 参数，启动 WiFi，调用 `esp_wifi_set_ps(WIFI_PS_NONE)` 和 `esp_wifi_set_max_tx_power(34)`（8dBm），等待 IP 信号量后打印访问地址。

---

## 2. 手机网关端（`server/`，Python 3 + Flask）

### 2.1 文件总览

| 文件路径 | 职责与内容总结 |
|---|---|
| `app.py` | Flask 应用工厂 `create_app()` + 进程入口 `main()`：建帧中枢、录像器、检测器，起 6 个后台守护线程，挂蓝图，启动 HTTP 服务 |
| `config.py` | 所有可配置参数（默认设备地址可用 `ESP32_URL` 环境变量覆盖，端口用 `CAM_PORT` 覆盖） |
| `ctl.sh` | 后台启停脚本：`nohup python app.py` 运行，PID 写 `cam.pid`，启动前自动获取 `termux-wake-lock` 防休眠 |
| `core/hub.py` | `FrameHub`：最新帧缓存（`threading.Condition`）、观看者计数、设备健康状态与运动时间的线程安全封装 |
| `core/upstream.py` | 拉 ESP32 MJPEG 流：bytearray 缓冲区解析 multipart，切出完整 JPEG 发布到 hub；断线每秒重连 |
| `core/health.py` | 每 5s 轮询 `/health` 心跳；判离线；发现设备画面卡死（`frame_age_ms` 超 15s）时远程复位设备（带冷却） |
| `core/motion.py` | 每 0.5s 把最新帧转 80×60 灰度图，numpy 求相邻差均值，超过阈值刷新运动时间戳 |
| `core/policy.py` | 根据观看者数量与最近运动时间计算目标模式（`full`/`eco`），变化时调用 ESP32 `/power` 下发 |
| `core/recorder.py` | H.264 录像器：常驻 ffmpeg 编码进程、按 60s 切段、1GB 上限滚动清理、缩略图生成/抽帧、按段/全部删除、回放开关持久化 |
| `core/detector.py` | YOLOv8n ONNX 推理：letterbox 预处理、ONNX Runtime 推理、NMS 非极大值抑制、COCO 80 类中英名称映射 |
| `web/routes.py` | Flask 蓝图：所有页面与 REST/流接口的路由函数 |
| `web/templates/index.html` | 监控首页 HTML 结构（不含内联 CSS/JS） |
| `web/templates/playback.html` | 录像回放页：`<video controls>` 播放器 + 返回直播 + 下载链接 |
| `web/static/style.css` | 全部样式：浅色蓝白监控台主题、桌面/平板/手机三档媒体查询、清屏模式、横向录像条 |
| `web/static/app.js` | 全部前端逻辑：时钟、MJPEG 重连、状态轮询与帧率计算、检测框 Canvas 绘制、清屏、截图、录像列表/勾选/删除/开关 |

### 2.2 核心函数与方法

**`core/hub.py :: FrameHub`**

- `publish(jpeg)` / `wait_frame(last_seq, timeout)`：基于 `Condition` 的发布-订阅，等待新序号帧，超时返回 `(None, last_seq)`。
- `latest()`：非阻塞拿最新一帧（供录像、检测、运动检测用）。
- `add_viewer(delta)` / `viewer_count()`：增减/读取当前观看人数（决定全速还是节能的依据之一）。
- `update_health(data)` / `health_lost()`：更新或清除设备在线状态、温度、RSSI、帧龄。
- `mark_motion(score)`：记录一次运动分数和时间。

**`core/recorder.py :: Recorder`**

- `run(stop)`：录像主循环，30Hz 从 `hub.latest()` 取帧写入 ffmpeg 管道，到时切新段，每 5s 调 `cleanup()`。
- `_start_proc(now)` / `_kill_proc()`：启动/优雅收尾 ffmpeg 子进程（关 stdin 让 ffmpeg 写 moov 索引）。
- `list_segments()`：扫描 `seg_*.mp4` 按修改时间倒序返回（跳过 mtime 在 2 秒内的正在写文件）。
- `delete_segments(names, delete_all)`：删除指定或全部已完成段，同时删除对应 `.jpg` 缩略图。
- `thumb_path(name)`：返回缩略图路径；历史段没有缩略图时用 ffmpeg 抽 1 秒处一帧生成。
- `set_playback(enabled)` / `playback_enabled`：读写回放开关并落盘到 `playback.state`。
- `cleanup()`：总大小超 `data_limit` 时删最旧非当前段。

**`core/detector.py :: Detector`**

- `_infer(jpeg)`：把原图等比缩放进 640×640 灰边画布，转 `float32` 归一化 `(1,3,640,640)` 送入 ONNX Runtime；输出 `(8400, 84)` 解码置信度与坐标，映射回原图像素坐标并做 NMS，每项输出 `cls / name / zh / conf / box`。
- `run(stop)`：定时循环调用 `_infer(hub.latest())` 并记录推理耗时 `latency_ms`。
- `result()`：带锁返回最近一次结果。

**`web/routes.py`**

路由函数全部以 `bp`（`Blueprint`）注册，通过 `current_app.config` 取 `hub`、`recorder`、`detector`、`esp32_base` 实例，避免全局单例耦合。

**`web/static/app.js`**

- `connect()` / `onFrame()` / `onFail()`：给 `<img>` 挂载 `/stream?t=时间戳`；成功隐藏遮罩，出错显示“信号中断”遮罩并 1 秒后重连。
- `pollStatus()`：每秒拉 `/status`，用两次 `seq` 差和墙钟时间差算出显示帧率，更新指标块、状态胶囊、LIVE/ECO 标签。
- `pollDetections()` / `drawDetections(items)`：每秒拉 `/api/detections`，在 `<canvas>` 上按 `object-fit: contain` 的实际画面偏移和缩放比例画框与中文标签；清屏模式下跳过绘制。
- `toggleClean()`：切换 `body.clean` 类隐藏叠加信息，只切换按钮 `.active`（图标随之变化，按钮文字固定不变），记忆到 `localStorage`。
- `refreshRecordings()` / `renderSegList(segs)`：拉 `/api/recordings` 更新进度条与横向卡片列表；用“列表指纹”判断内容是否真的变化，不变就不重建 DOM（避免 5 秒轮询时打断勾选）。

---

## 3. 想改某个功能，去哪改？

| 需求 | 改哪里 | 备注 |
|---|---|---|
| 换 WiFi 名称/密码 | `firmware/component/BSP/board/bsp_board.h` 的 `BSP_WIFI_STA_SSID` / `BSP_WIFI_STA_PASS` | 热点需 2.4GHz；改完要重新编译烧录固件 |
| 改网关默认连接的摄像头地址 | `server/config.py` 的 `ESP32_DEFAULT_STREAM`，或启动时设环境变量 `ESP32_URL=http://IP/stream` | 用环境变量最方便，不用改代码 |
| 改实时预览分辨率 | `firmware/component/BSP/uvc_camera/uvc_camera.c` 的 `s_formats` 数组顺序 | 候选顺序调整即可，固件会自动尝试；分辨率越高 WiFi 占用越大 |
| 改节能抽帧比例 / 温度阈值 | `bsp_board.h` 的 `BSP_PWR_ECO_DIV`、`BSP_PWR_TEMP_LIMIT_C`、`BSP_PWR_TEMP_RECOVER_C` | 抽帧倍数 N 越大节能帧率越低 |
| 改“静止多久后进入节能” | `server/config.py` 的 `STATIC_HOLD_S`（默认 20s） | 手机端修改后重启网关即可，不用烧录 |
| 改运动灵敏度 | `server/config.py` 的 `MOTION_THRESHOLD`（默认 8.0，越小越灵敏） | 摄像头本身噪声也会贡献差分，不建议低于 4 |
| 改录像段长度或存储上限 | `server/config.py` 的 `SEGMENT_SECONDS`、`STORAGE_DATA_LIMIT` | 删旧策略在 `core/recorder.py :: cleanup` |
| 改录像码率/画质 | `server/config.py` 的 `RECORD_CRF`（越小越清晰，默认 28）、`RECORD_FPS` | 若不想录像时重复补帧保持时长，可改 `core/recorder.py` |
| 改 YOLO 置信度/频率 | `server/config.py` 的 `YOLO_CONF`、`YOLO_INTERVAL_S` | 类别中文名在 `core/detector.py` 的 `COCO_NAMES_ZH` |
| 改网页配色/布局 | `server/web/static/style.css` | 手机修改即传即生效，刷新浏览器即可 |
| 改网页文字/按钮/卡片结构 | `server/web/templates/index.html` | 回放按钮事件在 `app.js` |
| 改前端交互 | `server/web/static/app.js` | 无需重烧固件，网关会自动静态返回新文件 |

---

## 4. 本次整理清理了什么

在导出到本仓库前，已对源码做如下清理（与本地工作副本一致，仅固件 WiFi 密码在导出副本中换成占位符）：

1. **删除已废弃的多帧滤波模块** `core/deflicker.py`：多帧时域平均会导致运动拖影，最终方案不使用它；同时清掉 `upstream.py` 的 `flt` 参数、`app.py` 的构造与 `config.py` 的 `DEFLICKER_*` 配置。
2. **删除固件中的空占位目录** `component/BSP/LED/`（0 字节的 `LED.c`/`LED.h`）。
3. **清理历史遗留的死代码与过时注释**：早期串口 `uart_link` 模块和内嵌旧网页 `s_index_html` 此前已删除；本次进一步清理了 `main.c`、`uvc_camera.c`、根 `CMakeLists.txt` 里仍提及“串口画面链路”“LED 目录未创建”“轮休停流”的旧注释。
4. **消除硬编码耦合**：前端页面不再写死设备 IP（改由 `/status` 的 `esp32_host` 字段返回网关实际拉流地址）；`ctl.sh` 统一交给 `config.py` 读取环境变量（`ESP32_URL` / `CAM_PORT`），去掉脚本里重复的 IP 常量；导出副本中的真实 WiFi 密码替换为 `YOUR_WIFI_SSID` / `YOUR_WIFI_PASSWORD`。
5. **删除调试期遗留的无用代码**：移除固件开流时的 `probe_uvc_controls` 工频实验函数（模组默认即 50Hz，实测对条纹无效）、前端未再调用的 `fmtSec` 工具函数、`detector.py` 中多余的 `import config`。
6. **排除不入库的产物**：`build/`、`managed_components/`、`__pycache__`、运行日志、`cam.pid`、`server/storage/` 录像文件、`*.onnx` 模型权重均不进入仓库（见 `.gitignore`）。
