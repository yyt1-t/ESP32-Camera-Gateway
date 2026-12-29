# 部署手册与踩坑排错

本文覆盖从零把系统跑起来的完整步骤，以及开发过程中实测踩过的坑和对应的解决方法。

---

## 1. 硬件接线与供电检查

```text
外部 5V 电源正极 ──→ 摄像头 5V
外部 5V 电源负极 ──┬→ 摄像头 GND
                   └→ ESP32 板子 GND   （共地线必不可少！）
摄像头 DM ──→ ESP32 GPIO19
摄像头 DP ──→ ESP32 GPIO20
独立电源 ───→ ESP32 板子供电（日常独立供电、数据走 WiFi；USB 串口仅烧录与调试阶段使用）
```

**说明**：上图中的外部 5V 供摄像头、共地线是接线可靠性要求；正常部署时开发板与摄像头都不需要连电脑，数据经 WiFi 到手机网关，电脑只在烧录或排错时接一下 USB 看串口日志。

**为什么强调外部 5V 和共地**：
- 实测这款 ESP32-S3 兼容板的 `5V` 排针电压只有 **0.5V**（可能二极管压降或板载保护），直接给摄像头供电会让模组完全不枚举，串口只刷“未检测到摄像头”。
- 用外部 5V 供电时，如果外部地没和 ESP32 GND 连起来，DP/DM 电平参考不一致，同样无法枚举；把外部 GND 和板子 GND 接一根线即可，**不会把外部 5V 灌进电脑 USB**。
- 上电后 `usb_probe` 会打印 `DP(GPIO20)=x DM(GPIO19)=x`。若全为 0，先查摄像头 5V 供电与接线，不用查软件。
- USB 插拔瞬间如果串口看到 `E HUB: Root port reset failed` 而后又正常枚举，这是 USB-Serial-JTAG 引脚释放时的瞬态假连接日志，可以忽略。

---

## 2. ESP32-S3 固件编译与烧录

环境要求：
- ESP-IDF **v5.5.x**（开发验证使用 v5.5.5）
- 摄像头芯片 `esp32s3`（N16R8：16MB Flash，8MB Octal PSRAM）
- IDF 组件管理器需要联网下载 `espressif/usb_host_uvc`（版本 `^2.2.0`，开发时解析为 2.6.1）

步骤：

```bash
cd firmware
# 先改 component/BSP/board/bsp_board.h 里的 WiFi 账号密码（或留空 SSID 用板子自建热点）

idf.py set-target esp32s3
# 首次 set-target 会自动合并 sdkconfig.defaults 生成 sdkconfig
idf.py build
idf.py -p COM14 flash        # COM 口换成你的 CH340 串口号
```

查看日志（串口波特率为 **2000000**，不是常见的 115200）：

- 用 IDF 监视器：`idf.py -p COM14 monitor`（退出按 `Ctrl + ]`）
- 或用仓库附带的 Python 脚本（需 `pip install pyserial`）：

  ```bash
  python tools/serial_capture.py COM14 10 boot.log 2000000
  # 参数：串口 秒数 输出文件 波特率
  ```

成功启动的日志特征：

```text
I (3xxx) UVC检测: WiFi 已连接: SSID=...
I (4xxx) esp_netif_handlers: sta ip: 192.168.x.x, ...
I (4xxx) UVC检测: 尝试打开视频流: MJPEG 640x480@默认
I (5xxx) UVC检测: 摄像头打开成功: 实际格式 MJPEG 640x480 @ 30.0 fps
```

记住 `sta ip`（如 `192.168.1.50`），手机网关默认连接它的 `/stream`。

> 修改 `sdkconfig` 后如果改动没进固件：执行一次 `idf.py reconfigure` 或先 `touch sdkconfig` 再 build，强制重新生成 `build/config/sdkconfig.h`。

---

## 3. 安卓手机准备（无需 root，不用装 Ubuntu）

手机出厂自带 **Linux 内核 + Android 用户空间**，我们只需要 **Termux** 提供 Linux 命令行与软件包环境：

- **Termux 0.118.x**（建议从 F-Droid 或 GitHub 官方 Release 下载，国内应用商店版本过旧可能无法安装新包）
- **Termux:Boot**（可选但强烈建议）：用于手机重启后自动拉起 sshd 和网关，需与 Termux 同一来源签名
- 设置建议：
  1. 把 Termux 加入系统**电池优化白名单 / 允许后台运行**；
  2. 首次打开 Termux 后在终端里执行 `termux-setup-storage` 并授权（需要往内部存储拷文件时方便）；
  3. 服务器手机长期插电注意通风散热。

### 3.1 换可用的软件源（国内网络）

部分镜像（如清华 TUNA）当时对个别新包返回 403。实测**南京大学镜像**正常：

```bash
sed -i "s#https://mirrors.tuna.tsinghua.edu.cn/termux/apt/termux-main#https://mirrors.nju.edu.cn/termux/apt/termux-main#g" $PREFIX/etc/apt/sources.list
pkg update -y
```

如果升级过程中被中断或卡在配置确认界面，执行：

```bash
dpkg --force-confold --configure -a
pkg update -y
```

### 3.2 安装依赖

```bash
# 基础运行环境：Python、Pillow（运动检测/缩略图）、FFmpeg（H.264 录像）
pkg install -y python python-pillow ffmpeg

# YOLO 推理依赖：numpy 与 onnxruntime 在 TUR（Termux User Repository）里
pkg install -y tur-repo
pkg install -y python-numpy python-onnxruntime

# Web 框架：Flask（纯 Python，pip 可直接装，无需编译扩展）
pip install flask

# 远程管理（可选但推荐）：SSH 服务，端口固定为 8022（非 root 不能用 22 端口）
pkg install -y openssh
```

验证编码与推理可用性：

```bash
python --version
python -c "import PIL, numpy, onnxruntime, flask; print('deps ok')"
ffmpeg -version | head -1
ffmpeg -hide_banner -encoders 2>/dev/null | grep 264    # 确认有 libx264
```

> 实测旧安卓（骁龙 710）上 ffmpeg 硬件编码器 `h264_mediacodec` 报库加载错误，`libx265` 软件编码太慢（3 秒视频编了 11 秒），因此固定使用 **`libx264` 软件编码（`veryfast` / `crf 28` / 2 线程）**。

---

## 4. 上传网关代码与模型

电脑端可以 zip 打包 `server/` 通过 QQ/微信文件传输助手、U盘、`adb push` 或 SSH 传到手机。

若已配置 SSH（手机 IP 假定为 `192.168.1.20`）：

```bash
# 电脑端执行（把私钥路径换成你自己的，或省略 -i 用密码登录）
scp -P 8022 -r server/* u0_a292@192.168.1.20:~/cam-server/
```

然后在手机 Termux 里确认目录结构：

```text
~/cam-server/
├── app.py
├── config.py
├── ctl.sh
├── requirements.txt
├── core/
├── web/
└── models/
    ├── README.md
    └── download_model.sh
```

下载模型（国内把脚本里 `huggingface.co` 改成 `hf-mirror.com` 更快）：

```bash
cd ~/cam-server/models
sh download_model.sh
chmod +x ~/cam-server/ctl.sh ~/cam-server/models/download_model.sh
```

启动网关：

```bash
cd ~/cam-server
ESP32_URL="http://<ESP32的IP>/stream" sh ctl.sh start
```

常用命令：

| 命令 | 作用 |
|---|---|
| `sh ~/cam-server/ctl.sh status` | 查看进程是否在运行（显示 PID） |
| `sh ~/cam-server/ctl.sh log` | 查看最近 30 行日志 |
| `sh ~/cam-server/ctl.sh restart` | 重启网关（修改 `config.py` 后执行） |
| `ESP32_URL="http://新IP/stream" sh ~/cam-server/ctl.sh restart` | ESP32 的 DHCP IP 变了时，指定新地址重启网关 |

之后在同一局域网（同一个 WiFi/热点）的电脑或手机浏览器打开：

```text
http://<手机IP>:8080/
```

> 提示：如果电脑开了系统代理/VPN 加速器，访问 `192.168.x.x` 或 `10.x.x.x` 局域网地址可能不走直连而超时。请把局域网网段加入代理绕过名单，或用浏览器直连模式。

---

## 5. 开机自启动与远程 SSH 管理（可选）

### 5.1 配置 SSH 免密登录（方便电脑远程维护手机网关）

手机 Termux 执行：

```bash
mkdir -p ~/.ssh && chmod 700 ~/.ssh
sshd
```

把电脑的公钥（`~/.ssh/id_ed25519.pub` 或 `id_rsa.pub` 内容）写入手机 `~/.ssh/authorized_keys` 后，电脑即可：

```bash
ssh -p 8022 <手机用户名>@<手机IP>
# 手机用户名可在 Termux 执行 whoami 查看，形如 u0_a292
```

### 5.2 配置 Termux:Boot 开机自启

创建 `~/.termux/boot/start-sshd.sh`（注意目录是 `.termux/boot`）：

```sh
#!/data/data/com.termux/files/usr/bin/sh
termux-wake-lock
sshd
sleep 2
sh ~/cam-server/ctl.sh start
```

赋予执行权限：

```bash
mkdir -p ~/.termux/boot
chmod 700 ~/.termux/boot/start-sshd.sh
```

注意：
1. 安装好 Termux:Boot 后，**必须先手动打开一次 Termux:Boot 应用**，让它完成初始化注册自启权限。
2. 把 `termux-wake-lock` 放在最前能防止手机息屏后 CPU 休眠导致拉流/录像卡顿。
3. 如果手机重启后 SSH 能连但 8080 没开，通常是开机脚本只启动了 sshd、没启动 `ctl.sh start`，或 Termux 被系统省电策略杀掉后首次开机自启未触发。手动打开一次 Termux 执行 `sh ~/cam-server/ctl.sh start` 即可。

---

## 6. 踩坑与排错速查表

| 现象 | 真实原因 | 解决办法 |
|---|---|---|
| 串口一直刷“未检测到摄像头” | 摄像头外部 5V 未接/模组未供电，或 DM/DP 没接对，或漏了共地 | 检查外部 5V 与 GND 共地，确认 DM→GPIO19、DP→GPIO20；看 `usb_probe` 电平日志 |
| 开流报 `ESP_ERR_NOT_FOUND` | 代码请求了模组不支持的帧率（例如请求 15fps 实际只支持默认档） | 候选格式里 `fps` 设 `0.0f`（用设备默认帧率） |
| 板子连不上热点，`reason=201` | ESP32 只支持 **2.4GHz**，热点开了 5GHz 或自动双频不兼容 | 把手机热点频段改为 **2.4GHz** |
| WiFi 认证超时/握手失败（WPA3 热点） | WPA3-SAE 默认 PMF 配置不兼容 | 固件已配置 `pmf_cfg.capable=true`、`required=false`、`sae_pwe_h2e=WPA3_SAE_PWE_BOTH`；仍不行就把热点安全改为 WPA2 |
| 烧录 WiFi 版后串口板子掉线 | USB 供电不足（WiFi 启动瞬态电流大） | 开发板直连电脑 USB 口（别用扩展坞），固件已把发射功率降到 8dBm |
| 网页实时帧率只有 7~10 帧 | WiFi 默认开启 Modem 省电 + TCP 默认窗口 5760B（装不下 36KB 一帧） | 固件已加 `esp_wifi_set_ps(WIFI_PS_NONE)`，`sdkconfig.defaults` 已把 TCP 收发缓冲设为 32768 |
| 开几个页面后帧率集体暴跌 | 手机热点无线带宽被多路 MJPEG 并发分发占满 | 减少同时观看页面；节能模式下本来就是 3fps，正常观看会自动回 30fps |
| 画面偶尔闪一下（花半张图） | 模组偶发输出残缺 JPEG（缺 `FF D9`） | 固件 `frame_cb` 已过滤残帧并把长度截到 EOI，已解决 |
| 画面有缓慢移动的横向条纹 | 室内 50Hz 灯光的 **100Hz 亮度频闪** + 摄像头**卷帘快门**；该模组标称 50Hz 但抗闪不生效 | 属物理现象：白天关室内灯或换无频闪灯具可消除；多帧平均滤波虽能压条纹但会引入拖影，故本项目选择不滤波 |
| 看了一会提示离线，但 ESP32 还能 ping 通 | UVC 模组偶发停止帧回调（卡流），而 WiFi 还在 | 已做多层自愈（10s 关流重开 / 网关心跳 15s 无帧远程重启）；摄像头断电恢复后网关会自动重连，无需重启网关 |
| 摄像头断电重上电后一直没画面 | 看串口是否有重连日志；或板子被复位后正在重试 | 手动 `GET http://<ESP32_IP>/power?reboot=1` 或断电重启一次 ESP32 |
| ESP32 的 IP 重启后变了 | 路由器/热点 DHCP 重新分配 | 固件不支持 mDNS 时按串口日志新 IP 用 `ESP32_URL=... sh ctl.sh restart` 重启网关；也可在路由器里绑定静态 DHCP |
| 外网（不在家）无法访问手机网关 | 局域网 IP 只能内网访问；且公网服务器无法主动连 NAT 后的 ESP32 | 内网阶段用同一 WiFi；要上公网需加内网穿透或设备主动推流模块，注意手机/云服务器带宽费用 |
