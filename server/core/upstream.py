import http.client
import re
import urllib.parse

CL_LEN = re.compile(rb"Content-Length:\s*(\d+)")


def pull_stream(url, hub, stop):
    """连接 ESP32 /stream 并循环切出完整 JPEG 帧，异常时抛出由外层重连

    Args:
        url: ESP32 的 MJPEG 流地址
        hub: 帧中枢（收到帧后 publish）
        stop: 停止事件
    """
    parts = urllib.parse.urlsplit(url)
    hub.set_esp32_host(f"{parts.hostname}:{parts.port or 80}")  # 记录设备地址供页面展示 | 主机:端口 | → 侧栏显示
    conn = http.client.HTTPConnection(parts.hostname, parts.port or 80, timeout=5)  # 建到 ESP32 的 HTTP 连接 | 主机+端口 | → 连接对象
    conn.request("GET", parts.path or "/")  # 请求 MJPEG 流 | GET /stream | → 响应待读
    resp = conn.getresponse()  # 取响应头 | 无 | → 200 才继续
    if resp.status != 200:
        raise ConnectionError(f"upstream status {resp.status}")
    hub.upstream_ok = True
    buf = bytearray()  # 累积缓冲区：原地追加，避免 bytes 反复拼接拷贝
    while not stop.is_set():
        chunk = resp.read(8192)  # 读一段流数据 | 最多 8KB | → 空表示上游断开
        if not chunk:
            raise ConnectionError("upstream closed")
        buf += chunk  # bytearray 原地扩展 | 复用已分配内存 | → 无整块复制
        consumed = 0
        while True:
            head_end = buf.find(b"\r\n\r\n", consumed)
            if head_end < 0:
                break
            m = CL_LEN.search(buf, consumed, head_end)  # 只在头部范围内匹配 | 字节偏移 | → 不切片整块缓冲
            if not m:
                consumed = head_end + 4
                continue
            total = head_end + 4 + int(m.group(1))
            if len(buf) < total:
                break
            jpeg = bytes(buf[head_end + 4:total])  # 只把当前帧复制一次成 bytes | 帧区间 | → 供下游独立持有
            consumed = total
            hub.publish(jpeg)  # 发布完整原始帧 | JPEG 字节 | → 唤醒观看线程与录像（无多帧滤波、无拖影）
        if consumed:
            del buf[:consumed]  # 丢弃已消费前缀 | 已发布帧+分片头 | → 缓冲只留未完成帧


def upstream_loop(url, hub, stop):
    """持续拉流，断线后每秒重试一次

    Args:
        url: ESP32 的 MJPEG 流地址
        hub: 帧中枢
        stop: 停止事件
    """
    while not stop.is_set():
        try:
            pull_stream(url, hub, stop)
        except Exception as exc:  # 连接失败、超时、上游关闭都走重连
            hub.upstream_ok = False
            print(f"[upstream] {type(exc).__name__}: {exc}", flush=True)
        stop.wait(1.0)
