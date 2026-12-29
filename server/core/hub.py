import threading
import time


class FrameHub:
    """帧中枢：保存最新帧、观看者计数、设备状态与运动时间，供各线程共享"""

    def __init__(self):
        self._cond = threading.Condition()
        self._jpeg = None
        self._seq = 0
        self._viewers = 0
        self.upstream_ok = False
        self.device_online = False
        self.pwr_state = "full"
        self.target_fps = 30
        self.temp_c = None
        self.rssi = None
        self.frame_age_ms = None
        self.last_hb = 0.0
        self.last_motion_ts = time.time()
        self.motion_score = 0.0
        self.esp32_host = ""

    def set_esp32_host(self, host):
        """记录当前拉流的设备地址（host:port）"""
        self.esp32_host = host

    def publish(self, jpeg):
        """发布一帧 JPEG 并唤醒所有等待的观看线程"""
        with self._cond:
            self._jpeg = jpeg
            self._seq += 1
            self._cond.notify_all()

    def wait_frame(self, last_seq, timeout=5.0):
        """等序号大于 last_seq 的新帧；超时返回 (None, last_seq)"""
        with self._cond:
            if self._seq == last_seq:
                self._cond.wait(timeout)
            if self._seq == last_seq or self._jpeg is None:
                return None, last_seq
            return self._jpeg, self._seq

    def latest(self):
        """返回最新一帧 JPEG（无帧时返回 None）"""
        with self._cond:
            return self._jpeg

    def status(self):
        """返回状态字典（供 /status 输出）"""
        with self._cond:
            age = round(time.time() - self.last_hb, 1) if self.last_hb else None
            motion_age = round(time.time() - self.last_motion_ts, 1)
            return {
                "upstream_ok": self.upstream_ok,
                "seq": self._seq,
                "frame_bytes": len(self._jpeg) if self._jpeg else 0,
                "viewers": self._viewers,
                "device_online": self.device_online,
                "pwr_state": self.pwr_state,
                "target_fps": self.target_fps,
                "temp_c": self.temp_c,
                "rssi": self.rssi,
                "frame_age_ms": self.frame_age_ms,
                "last_hb_age": age,
                "motion_score": round(self.motion_score, 1),
                "last_motion_age": motion_age,
                "esp32_host": self.esp32_host,
            }

    def add_viewer(self, delta):
        """调整当前观看者计数"""
        with self._cond:
            self._viewers += delta

    def viewer_count(self):
        """返回当前观看者数量"""
        with self._cond:
            return self._viewers

    def mark_motion(self, score):
        """记录一次画面运动（差分值），刷新运动时间戳"""
        with self._cond:
            self.motion_score = score
            self.last_motion_ts = time.time()

    def update_health(self, data):
        """记录一次成功心跳并更新设备状态（解析 /health 返回的 JSON）"""
        with self._cond:
            self.device_online = True
            self.pwr_state = data.get("state", "full")
            self.target_fps = data.get("target_fps", 30)
            self.temp_c = data.get("temp_c")
            self.rssi = data.get("rssi")
            self.frame_age_ms = data.get("frame_age_ms")
            self.last_hb = time.time()

    def health_lost(self):
        """连续多次心跳失败：标记设备离线"""
        with self._cond:
            self.device_online = False
