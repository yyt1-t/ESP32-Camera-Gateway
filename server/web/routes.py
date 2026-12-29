import http.client
import time
import urllib.parse

from flask import Blueprint, Response, abort, current_app, jsonify, render_template, request, send_file

import config
from core.policy import send_esp32_power

bp = Blueprint("cam", __name__)


def _mjpeg_header(n):
    """拼装一帧 MJPEG 分片头"""
    return (f"--frame\r\nContent-Type: image/jpeg\r\nContent-Length: {n}\r\n\r\n").encode()


@bp.get("/")
def index():
    """返回监控首页"""
    return render_template("index.html")


@bp.get("/status")
def status():
    """返回网关与设备状态 JSON"""
    return jsonify(current_app.config["hub"].status())


@bp.get("/stream")
def stream():
    """实时流：每个观看者一个 MJPEG 响应，观看期间计入 viewers 让设备保持全速"""
    hub = current_app.config["hub"]

    def gen():
        hub.add_viewer(1)  # 计入观看者 | +1 | → 策略立刻恢复全速
        last = 0
        last_data = time.time()
        try:
            while True:
                jpeg, last = hub.wait_frame(last, 5.0)  # 取最新一帧 | 上次序号 | → 超时返回 None
                if jpeg is None:
                    if time.time() - last_data > 10.0:
                        break  # 上游长时间无帧（设备卡死/离线）：结束连接让页面重连并清理观看计数
                    continue
                last_data = time.time()
                yield _mjpeg_header(len(jpeg)) + jpeg + b"\r\n"  # 写一段分片 | 头+JPEG | → 浏览器持续换图
        finally:
            hub.add_viewer(-1)  # 断开后减计数 | -1 | → 无人观看可进节能

    resp = Response(gen(), mimetype="multipart/x-mixed-replace; boundary=frame")
    resp.headers["Cache-Control"] = "no-store"
    return resp


@bp.get("/power")
def power():
    """手动切换推流模式（调试用）：/power?mode=full|eco"""
    mode = request.args.get("mode", "")
    if mode not in ("full", "eco"):
        return jsonify({"ok": False, "error": "mode must be full|eco"}), 400
    ok = send_esp32_power(current_app.config["esp32_base"], mode)  # 转发指令给 ESP32 | full/eco | → 1 秒内生效
    return jsonify({"ok": ok, "mode": mode})


@bp.get("/api/recordings")
def recordings():
    """返回录像段列表、存储占用与回放开关状态（供页面回放面板）"""
    rec = current_app.config["recorder"]
    return jsonify({
        "quota_bytes": config.STORAGE_QUOTA_BYTES,
        "limit_bytes": config.STORAGE_DATA_LIMIT,
        "used_bytes": rec.total_size(),
        "playback_enabled": rec.playback_enabled,
        "segments": rec.list_segments(),
    })


@bp.post("/api/playback")
def playback_switch():
    """回放开关：JSON {"enabled": true|false}，关闭后仍继续录像但禁止回放"""
    rec = current_app.config["recorder"]
    data = request.get_json(silent=True) or {}
    if "enabled" not in data:
        return jsonify({"ok": False, "error": "enabled required"}), 400
    rec.set_playback(bool(data["enabled"]))  # 持久化回放开关 | true/false | → /playback 放行或拒绝
    return jsonify({"ok": True, "playback_enabled": rec.playback_enabled})


@bp.post("/api/recordings/delete")
def recordings_delete():
    """删除录像：JSON {"names": [...]} 删指定段，{"all": true} 清空全部已完成段"""
    rec = current_app.config["recorder"]
    data = request.get_json(silent=True) or {}
    names = data.get("names") or []
    delete_all = bool(data.get("all"))
    if not delete_all and not names:
        return jsonify({"ok": False, "error": "names or all required"}), 400
    deleted = rec.delete_segments(names=names, delete_all=delete_all)  # 删除指定/全部段 | 跳过正在写的段 | → 删除清单
    return jsonify({
        "ok": True,
        "deleted": deleted,
        "used_bytes": rec.total_size(),
        "limit_bytes": config.STORAGE_DATA_LIMIT,
        "segments": rec.list_segments(),
    })


@bp.get("/thumb/<name>")
def thumb(name):
    """返回某段录像的缩略图（无缩略图时现场抽帧生成）"""
    rec = current_app.config["recorder"]
    if not rec.segment_exists(name):
        abort(404)
    p = rec.thumb_path(name)  # 取或生成缩略图 | 段名 | → JPG 路径/None
    if p is None:
        abort(404)
    resp = send_file(p, mimetype="image/jpeg")
    resp.headers["Cache-Control"] = "public, max-age=86400"
    return resp


@bp.get("/playback")
def playback_page():
    """回放页面：?name=<段名>"""
    rec = current_app.config["recorder"]
    if not rec.playback_enabled:
        abort(403)
    name = request.args.get("name", "")
    if not rec.segment_exists(name):
        abort(404)
    return render_template("playback.html", name=name)


@bp.get("/playback/<name>")
def playback_stream(name):
    """回放 mp4 录像段（支持 Range，可拖动进度条）"""
    rec = current_app.config["recorder"]
    if not rec.playback_enabled:
        abort(403)
    if not rec.segment_exists(name):
        abort(404)
    return send_file(rec.dir / name, mimetype="video/mp4", conditional=True)  # 返回 mp4 文件 | 支持 Range | → 浏览器 <video> 播放


@bp.get("/api/detections")
def detections():
    """返回最近一次 YOLO 检测结果（框坐标基于原始帧像素）"""
    det = current_app.config.get("detector")
    if det is None:
        return jsonify({"enabled": False, "ts": 0, "latency_ms": 0, "items": []})
    return jsonify(det.result())


@bp.get("/api/logs")
def device_logs():
    """代理获取 ESP32 的 /logs 文本日志，供网页通过 WiFi 远程查看设备日志（无需 USB 串口）"""
    base = current_app.config["esp32_base"]
    parts = urllib.parse.urlsplit(base)
    try:
        conn = http.client.HTTPConnection(parts.hostname, parts.port or 80, timeout=3)  # 短连接请求设备日志 | 主机:端口 | → 3秒超时快速返回
        conn.request("GET", "/logs")  # 拉取设备内存日志 | GET /logs | → 纯文本
        resp = conn.getresponse()
        body = resp.read(20000).decode("utf-8", errors="replace")  # 读取文本日志 | 上限20KB | → UTF-8 字符串
        conn.close()
        out = Response(body, mimetype="text/plain; charset=utf-8")  # 原样转发日志文本 | 编码 utf-8 | → 页面 <pre> 展示
        out.headers["Cache-Control"] = "no-store"
        return out
    except Exception as exc:
        return Response(f"设备日志拉取失败（设备离线或网络波动）：{exc}\n", mimetype="text/plain; charset=utf-8")
