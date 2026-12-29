#!/usr/bin/env python3
"""手机网关 Flask 入口：装配帧中枢、后台线程与 Web 路由"""

import argparse
import logging
import threading
import urllib.parse

from flask import Flask

import config
from core import detector, health, motion, policy, recorder, upstream
from core.hub import FrameHub
from web.routes import bp


def create_app(hub, rec, esp32_base, det=None):
    """创建 Flask 应用并挂载蓝图

    Args:
        hub: 帧中枢
        rec: 录像队列
        esp32_base: ESP32 根地址（用于 /power 转发）
        det: YOLO 检测器（可为 None）
    """
    app = Flask(
        __name__,
        template_folder=str(config.TEMPLATE_DIR),
        static_folder=str(config.STATIC_DIR),
    )
    app.config["hub"] = hub
    app.config["recorder"] = rec
    app.config["esp32_base"] = esp32_base
    app.config["detector"] = det
    app.register_blueprint(bp)
    return app


def main():
    """解析参数、启动后台线程并运行 Flask 服务"""
    ap = argparse.ArgumentParser()
    ap.add_argument("--esp32", default=config.ESP32_DEFAULT_STREAM, help="ESP32 MJPEG 地址")
    ap.add_argument("--port", type=int, default=config.HTTP_PORT, help="本机监听端口")
    args = ap.parse_args()

    parts = urllib.parse.urlsplit(args.esp32)
    esp32_base = f"{parts.scheme}://{parts.netloc}"

    hub = FrameHub()
    rec = recorder.Recorder(
        config.STORAGE_DIR,
        config.STORAGE_DATA_LIMIT,
        config.SEGMENT_SECONDS,
        fps=config.RECORD_FPS,
        crf=config.RECORD_CRF,
        preset=config.RECORD_PRESET,
        threads=config.RECORD_THREADS,
    )
    rec.bind(hub)
    det = detector.Detector(
        hub,
        config.YOLO_MODEL,
        conf=config.YOLO_CONF,
        iou=config.YOLO_IOU,
        interval=config.YOLO_INTERVAL_S,
        threads=config.YOLO_THREADS,
    )

    stop = threading.Event()
    threads = [
        (upstream.upstream_loop, (args.esp32, hub, stop)),          # 拉 ESP32 流 | 断线重连
        (health.health_loop, (esp32_base, hub, stop, config.HEALTH_INTERVAL_S)),  # 心跳轮询 | 设备状态
        (motion.motion_loop, (hub, stop)),                          # 画面差分 | 运动检测
        (policy.policy_loop, (esp32_base, hub, stop)),              # 调速策略 | full/eco
        (rec.run, (stop,)),                                         # H.264 录像 | 分段/清理
        (det.run, (stop,)),                                         # YOLO 检测 | 每 2 秒一帧
    ]
    for target, targs in threads:
        threading.Thread(target=target, args=targs, daemon=True).start()

    logging.getLogger("werkzeug").setLevel(logging.ERROR)  # 关闭逐请求日志 | 避免刷屏
    app = create_app(hub, rec, esp32_base, det)
    print(f"gateway(flask) on http://0.0.0.0:{args.port} pull {args.esp32} storage={config.STORAGE_DIR}", flush=True)
    app.run(host="0.0.0.0", port=args.port, threaded=True, debug=False, use_reloader=False)


if __name__ == "__main__":
    main()
