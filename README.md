# ESP32-Camera-Gateway

基于 **ESP32-S3 + UVC USB 摄像头 + 旧安卓手机（Termux）** 的低成本智能视频监控系统。
ESP32 负责摄像头采集与 WiFi 推流，旧安卓手机充当家庭服务器：实时转发、H.264 录像、YOLO 目标检测、画面运动检测与变频调速。

## 为什么这样设计

- **ESP32-S3 算力与编码能力有限**：没有 H.264 硬编码器、跑不动 YOLO。因此板端只做 UVC 采集、原帧转发和轻量抽帧调速。
- **家里淘汰的旧安卓手机性能富余**：8 核 CPU、数 GB 内存、大容量存储，装上 Termux 就能跑 Python + FFmpeg + ONNX Runtime，充当本地边缘服务器，不需要额外购买云服务器或开发板。
- **浏览器端零插件**：实时监控用浏览器原生支持的 MJPEG（`multipart/x-mixed-replace`），录像回放用 H.264 MP4（`<video>` 可拖动进度条），手机/电脑同一局域网都能看。

## 系统架构

```mermaid
flowchart LR
    subgraph HW["采集端（ESP32-S3）"]
        C["SCF-20U UVC 摄像头<br/>MJPEG 640×480@30fps<br/>外部 5V 供电"] -->|USB OTG GPIO19/20| UVC["uvc_camera<br/>帧校验 / 截断补零 / 节能抽帧"]
        UVC --> FS["web_stream<br/>PSRAM 3 帧槽 + 引用计数"]
        FS --> WS["web_server (esp_http_server)<br/>/stream · /health · /power"]
        PM["power_mgr<br/>变频调速 · 过温保护 · WiFi看门狗"] --> UVC
    end

    subgraph SRV["边缘服务器（安卓手机 Termux / Python Flask）"]
        UP["core/upstream.py<br/>拉流 + bytearray 切帧 + 断线重连"] --> HUB["core/hub.py<br/>最新帧中枢（Condition）"]
        HUB --> WEB["web/routes.py (Flask)<br/>/stream · / · /playback"]
        HUB --> MOT["core/motion.py<br/>numpy 80×60 帧差"]
        MOT --> POL["core/policy.py<br/>有人看/有运动→全速<br/>静止无人看→eco 3fps"]
        POL -->|GET /power?mode=eco/full| WS
        HB["core/health.py<br/>5s 心跳 + 卡死远程重启"] -->|GET /health| WS
        HUB --> REC["core/recorder.py<br/>ffmpeg libx264 分段 MP4"]
        HUB --> DET["core/detector.py<br/>YOLOv8n ONNX Runtime"]
        REC --> FS_DISK[("storage/*.mp4<br/>1GB 上限环形覆盖")]
    end

    WS -->|HTTP 80 /stream| UP
    HB --> WS
    WEB --> BR["浏览器<br/>电脑 / 手机 · 实时画面 + 检测框 + 录像回放"]
```

## 功能特性

- **UVC USB 摄像头采集**：通过 `espressif/usb_host_uvc` 驱动 USB 摄像头（实测 SCF-20U，VID `0x349C` / PID `0x3307`），自动尝试候选分辨率；帧回调校验 `FF D8 ... FF D9` 并剔除模组尾部补零，丢弃残缺帧避免网页闪烁。
- **设备日志走 WiFi**：`log_ring` 内存环形缓冲保存最近 60 行日志并通过 `/logs` 提供纯文本接口，网页「日志」按钮弹窗实时查看，运行时不接 USB 也能看日志。
- **网页监控台（电脑/手机自适应）**：浅色蓝白主题、视频与状态对齐布局、全屏 / 截图 / 清屏（一键隐藏所有画面叠加信息）/ 断线重连；检测框与标签**中文显示**（80 类中文映射）。
- **H.264 录像与横向回放条**：手机端 `ffmpeg`（`libx264`）编码为 60 秒一段的 `.mp4`，支持拖动进度条、按原始节奏回放、每段缩略图预览。
- **录像管理**：回放开关（关闭回放仍可录像和删除录像）、按段勾选删除、全部清除；2GB 空间规划 / 1GB 数据上限环形覆盖（超过自动删最旧段）。
- **智能变频调速（省电降温但不黑屏）**：有人观看或画面有运动 → 全速 30fps；无人看且静止满 20 秒 → 自动降到约 3fps（10 抽 1），芯片温度 ≥65℃ 强制低速、≤55℃ 恢复。
- **多层看门狗自愈**：固件端 10 秒无帧自动重开视频流、2 分钟内 4 次卡死整机重启、WiFi 失联 120 秒重启、TWDT 任务看门狗；手机网关端 5 秒心跳轮询、15 秒无新帧远程重启（60 秒冷却）、拉流断线自动重连、观看连接清理。

## 目录结构

```text
ESP32-Camera-Gateway/
├── README.md                    # 项目总览与快速开始
├── LICENSE                      # MIT（自有代码）；模型权重另遵循 AGPL-3.0
├── .gitignore                   # 忽略 build/、managed_components/、录像、模型权重等
├── docs/
│   ├── architecture.md          # 系统架构、FreeRTOS 任务、并发同步与可靠性设计
│   ├── code-guide.md            # 两端代码逐文件总结与函数索引、修改指南
│   └── deployment.md            # 编译烧录、手机 Termux 部署、常见踩坑排错
├── firmware/                    # ESP32-S3 固件（ESP-IDF v5.x 工程）
│   ├── CMakeLists.txt
│   ├── sdkconfig.defaults       # 16MB Flash / Octal PSRAM / 串口日志 / TCP 窗口 / TWDT 配置
│   ├── main/                    # main.c：只负责按顺序初始化各 BSP 模块
│   └── component/BSP/
│       ├── board/bsp_board.h    # 所有引脚、WiFi、HTTP、功耗参数宏
│       ├── usb_probe/           # 上电 GPIO19/20 静态电平自检
│       ├── usb_host_port/       # USB Host 协议栈安装与事件任务
│       ├── uvc_camera/          # UVC 驱动、格式协商、帧回调、卡死看护
│       ├── web_stream/          # PSRAM 共享帧槽池
│       ├── wifi_link/           # WiFi STA / AP 连接
│       ├── web_server/          # HTTP /stream /health /power
│       ├── power_mgr/           # 变频节能、过温保护、看门狗喂狗
│       └── log_ring/            # 日志环形缓冲（内存留存最近 60 行，/logs 输出）
├── server/                      # 手机端 Python Flask 网关（在 Termux 运行）
│   ├── app.py                   # 入口：装配各后台线程 + Flask 服务
│   ├── config.py                # 端口、设备地址、运动阈值、录像配额、YOLO 参数
│   ├── ctl.sh                   # start/stop/restart/status/log 启停脚本
│   ├── requirements.txt         # pip 依赖（flask、pillow）
│   ├── core/                    # hub / upstream / health / motion / policy / recorder / detector
│   ├── web/                     # routes.py + templates + static（HTML/CSS/JS 分离）
│   ├── models/                  # YOLOv8n ONNX 下载脚本与说明（权重不入库）
│   └── storage/                 # 运行时自动生成：录像 MP4、缩略图、回放开关状态
└── tools/                       # 电脑端调试辅助脚本
    ├── serial_capture.py        # 读取串口日志到文件（默认 2Mbps）
    └── reset_capture.py         # DTR/RTS 脉冲复位 ESP32 并抓完整启动日志
```

## 硬件与接线

| 项目 | 说明 |
|---|---|
| 主控板 | ESP32-S3 N16R8（16MB Flash + 8MB PSRAM） |
| 摄像头 | USB UVC 摄像头（实测 SCF-20U，640×480 MJPEG） |
| 摄像头供电 | 外部稳定 5V 电源（Type-C 接口） |
| 日志 | 运行时数据全部走 WiFi，传到手机 |
| 网络 | ESP32 与安卓手机连同一个 **2.4GHz** WiFi（推荐手机热点，须开 2.4GHz 而非 5GHz） |
| 服务器手机 | 任意性能尚可的安卓手机，安装 Termux + Termux:Boot（无需 root） |

## 快速开始

### 1. 烧录固件（电脑端）

1. 编辑 `firmware/component/BSP/board/bsp_board.h`：
   - 把 `BSP_WIFI_STA_SSID` / `BSP_WIFI_STA_PASS` 改成你的 2.4GHz WiFi 名和密码（留空 SSID 则板子自建热点 `ESP32-S3-CAM`）；
   - 可用 `BSP_HTTP_PORT` 修改端口（默认 80）。
2. 用 ESP-IDF v5.5 编译烧录（首次使用 `sdkconfig.defaults` 会自动生效，详见 [docs/deployment.md](docs/deployment.md)）：

   ```bash
   cd firmware
   idf.py set-target esp32s3
   idf.py build
   idf.py -p COMx flash
   ```

3. 查看 ESP32 获取到的局域网 IP（可在路由器/热点连接设备列表中查看；开发调试时也可接 USB 串口看日志，波特率 2Mbps）。正常运行后拔掉 USB 线，数据全部走 WiFi。

### 2. 部署手机网关（安卓 Termux）

在 Termux 中安装基础环境（详细原因见部署文档）：

```bash
pkg update -y
pkg install -y python python-pillow ffmpeg tur-repo
pkg install -y python-numpy python-onnxruntime
pip install flask
```

把 `server/` 上传到 Termux 的 `~/cam-server`（可 `scp` 或解压复制），然后下载模型、启动：

```bash
cd ~/cam-server/models && sh download_model.sh   # 国内下载可把脚本内 huggingface.co 换成 hf-mirror.com
cd ~/cam-server
ESP32_URL="http://<上一步的ESP32_IP>/stream" sh ctl.sh start
```

浏览器访问 **`http://<手机IP>:8080/`** 即可看到监控首页。

## 常用配置参数

修改 `server/config.py` 或 `firmware/component/BSP/board/bsp_board.h`：

| 参数名 | 中文含义 | 默认值 | 位置 |
|---|---|---|---|
| `ESP32_DEFAULT_STREAM` | ESP32 拉流地址（可被环境变量 `ESP32_URL` 覆盖） | `http://192.168.1.100/stream` | `server/config.py` |
| `HTTP_PORT` | 手机网关 Web 端口（可被 `CAM_PORT` 覆盖） | `8080` | `server/config.py` |
| `MOTION_THRESHOLD` | 判定画面运动的 80×60 灰度差分阈值 | `8.0` | `server/config.py` |
| `STATIC_HOLD_S` | 无人观看且静止多少秒后切节能低速 | `20.0` 秒 | `server/config.py` |
| `STORAGE_DATA_LIMIT` | 录像数据上限（达到后删最旧段） | `1024 MB`（2GB 的一半） | `server/config.py` |
| `SEGMENT_SECONDS` | 每段录像时长 | `60` 秒 | `server/config.py` |
| `YOLO_CONF` / `YOLO_INTERVAL_S` | YOLO 置信度阈值 / 检测间隔 | `0.35` / `2.0` 秒 | `server/config.py` |
| `BSP_WIFI_STA_SSID` / `BSP_WIFI_STA_PASS` | WiFi 名称与密码（须 2.4GHz） | 占位符（需自行修改） | `bsp_board.h` |
| `BSP_PWR_ECO_DIV` | 节能模式抽帧倍数（每 N 帧取 1 帧） | `10` | `bsp_board.h` |
| `BSP_PWR_TEMP_LIMIT_C` | 芯片过温强制节能阈值 | `65.0 ℃` | `bsp_board.h` |

## HTTP 接口

**ESP32 固件（端口 80）**

| 接口 | 方法 | 说明 |
|---|---|---|
| `/stream` | GET | MJPEG 流（`multipart/x-mixed-replace`），给网关或直连调试使用 |
| `/health` | GET | 设备状态 JSON：`state`、`target_fps`、`temp_c`、`rssi`、`uptime_s`、`frame_age_ms` 等 |
| `/power?mode=full\|eco` | GET | 手动切换全速 / 节能抽帧（调试接口） |
| `/power?reboot=1` | GET | 延迟 500ms 复位重启设备（供网关卡死自愈调用） |
| `/logs` | GET | 设备最近日志纯文本（内存环形缓冲，经 WiFi 读取，无需 USB 串口） |

**手机网关（端口 8080）**

| 接口 | 方法 | 说明 |
|---|---|---|
| `/` | GET | 监控首页（HTML） |
| `/stream` | GET | 网关转发实时 MJPEG 流；观看数会计入调速策略 |
| `/status` | GET | 网关 + 设备汇总状态 JSON（含存储/心跳/运动分数） |
| `/api/detections` | GET | 最近一次 YOLO 检测结果（含中英文类别 `name`/`zh`、置信度、框坐标） |
| `/api/recordings` | GET | 录像段列表、缩略图标记、存储占用与回放开关状态 |
| `/api/playback` | POST | 设置回放开关，JSON `{"enabled": true/false}` |
| `/api/recordings/delete` | POST | 删除录像：JSON `{"names": [...]}` 或 `{"all": true}`（跳过正在录的段） |
| `/thumb/<段名>` | GET | 录像段缩略图 JPG（无缓存时自动用 ffmpeg 抽帧生成） |
| `/playback?name=...` / `/playback/<name>` | GET | 回放页 / H.264 MP4 文件（支持 HTTP Range 拖动） |
| `/power?mode=full\|eco` | GET | 调试：手动下发调速指令给 ESP32 |
| `/api/logs` | GET | 代理转发设备 `/logs` 日志，页面「日志」按钮弹窗实时查看 |

## 文档

- [docs/architecture.md](docs/architecture.md)：系统架构、FreeRTOS 任务划分、锁与引用计数、自愈与节能联动原理
- [docs/code-guide.md](docs/code-guide.md)：两端逐文件代码总结、核心函数索引与“想改某个功能去哪改”速查
- [docs/deployment.md](docs/deployment.md)：完整部署步骤、Termux 自启动与踩坑排错记录

## 许可证与第三方说明

- 本仓库自有代码使用 **MIT License**（见 [LICENSE](LICENSE)）。
- **YOLOv8 模型权重**来自 Ultralytics，遵循 **AGPL-3.0** 许可证，仓库不包含权重文件，通过 `server/models/download_model.sh` 自行获取。若需闭源商用，请注意更换许可证兼容的模型或购买相应商业授权。
- 固件依赖 ESP-IDF（Apache-2.0）与乐鑫组件 `espressif/usb_host_uvc`（Apache-2.0）。
