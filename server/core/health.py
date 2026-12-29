import http.client
import json
import time
import urllib.parse

REBOOT_FRAME_AGE_MS = 15000   # 帧回调超过该毫秒数视为画面卡死，触发远程重启
REBOOT_COOLDOWN_S = 60.0      # 两次自动重启的最小间隔（秒）


def _reboot_device(parts):
    """向 ESP32 发 /power?reboot=1 让其 500ms 后复位"""
    try:
        conn = http.client.HTTPConnection(parts.hostname, parts.port or 80, timeout=2)  # 短连接发重启指令 | 设备主机+端口 | → 触发 500ms 后复位
        conn.request("GET", "/power?reboot=1")  # 远程复位 | reboot=1 | → 先回响应再重启
        resp = conn.getresponse()
        resp.read()
        conn.close()
    except Exception:
        pass


def health_loop(base_url, hub, stop, interval=5.0):
    """定时轮询 ESP32 /health 心跳；连续 3 次失败判离线；frame_age_ms 过大时远程重启设备自愈

    Args:
        base_url: 设备根地址（如 http://10.159.14.155）
        hub: 帧中枢（写入在线状态、模式、温度、RSSI、帧龄）
        stop: 停止事件
        interval: 心跳间隔秒数
    """
    parts = urllib.parse.urlsplit(base_url)
    fails = 0
    last_reboot = 0.0
    while not stop.is_set():
        try:
            conn = http.client.HTTPConnection(parts.hostname, parts.port or 80, timeout=2)  # 建短连接 | 设备主机+端口 | → 发一次心跳
            conn.request("GET", "/health")  # 请求设备状态 | GET /health | → JSON
            resp = conn.getresponse()
            body = resp.read(512)
            conn.close()
            if resp.status == 200:
                data = json.loads(body)
                hub.update_health(data)  # 更新在线与运行模式 | JSON 字段 | → 页面/策略使用
                fails = 0
                age = data.get("frame_age_ms", 0) or 0
                uptime = data.get("uptime_s", 0) or 0
                if uptime > 30 and age > REBOOT_FRAME_AGE_MS:
                    now = time.time()
                    if now - last_reboot > REBOOT_COOLDOWN_S:
                        last_reboot = now
                        print(f"[watchdog] 画面卡死 frame_age_ms={age}，请求设备重启", flush=True)
                        _reboot_device(parts)  # 远程重启 ESP32 | /power?reboot=1 | → 卡死自愈
            else:
                fails += 1
        except Exception:
            fails += 1
        if fails >= 3:
            hub.health_lost()  # 连续失败标记离线 | 无 | → 页面告警
        stop.wait(interval)
