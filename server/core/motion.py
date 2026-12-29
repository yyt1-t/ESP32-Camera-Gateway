import io

import numpy as np

try:
    from PIL import Image
except ImportError:
    Image = None

import config


def motion_loop(hub, stop, interval=0.5):
    """周期性对最新帧做 80x60 灰度差分，超过阈值即记为运动并刷新时间戳

    Args:
        hub: 帧中枢
        stop: 停止事件
        interval: 采样间隔秒数
    """
    if Image is None:
        return
    prev = None
    while not stop.is_set():
        jpeg = hub.latest()
        if jpeg is not None:
            try:
                g = Image.open(io.BytesIO(jpeg)).convert("L").resize((80, 60))
                cur = np.asarray(g, dtype=np.int16)  # 3200 像素灰度矩阵 | 80x60 | → int16 防相减溢出
                if prev is not None:
                    diff = float(np.abs(cur - prev).mean())  # numpy 向量化帧差均值 | 与上一采样帧 | → 0~255
                    if diff >= config.MOTION_THRESHOLD:  # 画面变化足够大 → 判定有人/物体进入
                        hub.mark_motion(diff)  # 刷新运动时间戳 | 差分值 | → 策略恢复全速
                prev = cur
            except Exception:
                pass
        stop.wait(interval)
