import http.client
import time
import urllib.parse

import config


def send_esp32_power(base_url, mode):
    """向 ESP32 下发推流模式，成功返回 True

    Args:
        base_url: 设备根地址（http://ip:port）
        mode: "full" 全速 或 "eco" 节能低速

    Returns:
        True 表示 /power 返回 200；连接失败或非 200 返回 False
    """
    parts = urllib.parse.urlsplit(base_url)
    try:
        conn = http.client.HTTPConnection(parts.hostname, parts.port or 80, timeout=2)  # 短连接下发指令 | 设备主机+端口 | → 同/异网段均可
        conn.request("GET", f"/power?mode={mode}")  # 切换推流速度 | full/eco | → 1 秒内生效
        resp = conn.getresponse()
        resp.read()
        conn.close()
        return resp.status == 200
    except Exception:
        return False


def policy_loop(base_url, hub, stop):
    """调速策略：有人观看或有运动 → 全速；无人看且长期静止 → 节能低速

    Args:
        base_url: 设备根地址（用于下发 /power 指令）
        hub: 帧中枢（读观看者数、运动时间、在线状态）
        stop: 停止事件
    """
    last_sent = None
    while not stop.is_set():
        now = time.time()
        viewers = hub.viewer_count()
        motion_recent = (now - hub.last_motion_ts) < config.MOTION_HOLD_S
        if viewers > 0 or motion_recent:
            want = "full"
        elif hub.device_online and (now - hub.last_motion_ts) >= config.STATIC_HOLD_S:
            want = "eco"
        else:
            want = None
        if want is not None and (want != last_sent or want != hub.pwr_state):
            if send_esp32_power(base_url, want):  # 下发调速指令 | full/eco | → 成功后记下已下发状态
                last_sent = want
                hub.pwr_state = want
        stop.wait(0.5)
