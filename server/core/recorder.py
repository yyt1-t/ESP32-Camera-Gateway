import io
import re
import subprocess
import threading
import time
from pathlib import Path

try:
    from PIL import Image
except ImportError:
    Image = None

NAME_RE = re.compile(r"^seg_\d{8}-\d{6}\.mp4$")


class Recorder:
    """H.264 录像队列：按 30fps 节拍把最新帧送进 ffmpeg（libx264）编码，每 60 秒由程序轮换重启 ffmpeg 生成独立 mp4 段"""

    def __init__(self, storage_dir, data_limit, seg_seconds, fps=30, crf=28, preset="veryfast", threads=2):
        self.dir = Path(storage_dir)
        self.dir.mkdir(parents=True, exist_ok=True)
        self.data_limit = data_limit
        self.seg_seconds = seg_seconds
        self.fps = fps
        self.crf = crf
        self.preset = preset
        self.threads = threads
        self._hub = None
        self._proc = None
        self._seg_start = 0.0
        self._seg_path = None
        self._seg_thumb_done = False
        self._lock = threading.Lock()
        self._pb_state_file = self.dir / "playback.state"
        self._playback_enabled = self._load_playback_state()

    def _load_playback_state(self):
        """读取持久化的回放开关（默认开启）"""
        try:
            return self._pb_state_file.read_text().strip() != "0"
        except OSError:
            return True

    @property
    def playback_enabled(self):
        """回放功能是否开启（关闭时仍继续录像，只禁止播放）"""
        return self._playback_enabled

    def set_playback(self, enabled):
        """设置回放开关并写入状态文件

        Args:
            enabled: True=允许回放，False=关闭回放（录像照常进行）
        """
        self._playback_enabled = bool(enabled)
        try:
            self._pb_state_file.write_text("1" if enabled else "0")
        except OSError:
            pass

    def bind(self, hub):
        """绑定帧中枢（取最新帧作为编码源）"""
        self._hub = hub

    def _cmd(self, out_path):
        """拼装 ffmpeg 命令：image2pipe(mjpeg) → libx264 → 单个 mp4"""
        return [
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
            "-f", "image2pipe", "-c:v", "mjpeg", "-framerate", str(self.fps), "-i", "-",
            "-an",
            "-c:v", "libx264", "-preset", self.preset, "-crf", str(self.crf),
            "-threads", str(self.threads),
            "-pix_fmt", "yuv420p", "-g", str(self.fps * 2), "-keyint_min", str(self.fps * 2), "-sc_threshold", "0",
            "-movflags", "+faststart",
            "-f", "mp4", str(out_path),
        ]

    def _next_path(self, now):
        """生成不与现有文件重名的段文件名"""
        name = time.strftime("seg_%Y%m%d-%H%M%S.mp4", time.localtime(now))
        p = self.dir / name
        if p.exists() or (self._seg_path is not None and Path(self._seg_path) == p):
            return self.dir / time.strftime("seg_%Y%m%d-%H%M%S.mp4", time.localtime(now + 1))
        return p

    def _start_proc(self, now):
        """启动新的 ffmpeg 进程并记录当前段起始时间/路径"""
        path = self._next_path(now)
        self._proc = subprocess.Popen(
            self._cmd(path),
            stdin=subprocess.PIPE,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        self._seg_path = path
        self._seg_start = now
        self._seg_thumb_done = False

    def _kill_proc(self):
        """关闭 stdin 让 ffmpeg 收尾（写 moov），超时再强杀"""
        p, self._proc = self._proc, None
        if p is None:
            return
        try:
            if p.stdin:
                p.stdin.close()
            p.wait(timeout=5)
        except Exception:
            try:
                p.kill()
            except Exception:
                pass

    def _save_thumb(self, jpeg):
        """把本段第一帧缩成缩略图存到同名 .jpg（回放列表预览用）

        Args:
            jpeg: 当前段首帧 JPEG 字节
        """
        out = Path(self._seg_path).with_suffix(".jpg")
        try:
            if Image is not None:
                im = Image.open(io.BytesIO(jpeg)).convert("RGB")
                w = 320
                h = max(1, round(im.height * w / im.width))
                im = im.resize((w, h))
                buf = io.BytesIO()
                im.save(buf, "JPEG", quality=80)
                out.write_bytes(buf.getvalue())
            else:
                out.write_bytes(jpeg)
        except Exception:
            pass
        self._seg_thumb_done = True

    def thumb_path(self, name):
        """返回段对应的缩略图路径；没有则用 ffmpeg 从 mp4 抽一帧生成"""
        if not NAME_RE.match(name):
            return None
        thumb = (self.dir / name).with_suffix(".jpg")
        if thumb.is_file() and thumb.stat().st_size > 0:
            return thumb
        src = self.dir / name
        if not src.is_file():
            return None
        cmd = [
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
            "-ss", "1", "-i", str(src),
            "-frames:v", "1", "-vf", "scale=320:-2", "-q:v", "5", str(thumb),
        ]
        try:
            subprocess.run(cmd, timeout=10, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except Exception:
            return None
        return thumb if thumb.is_file() and thumb.stat().st_size > 0 else None

    def delete_segments(self, names=None, delete_all=False):
        """删除已完成的录像段（连同缩略图），正在写入的段不可删

        Args:
            names: 要删除的段文件名列表
            delete_all: True 时删除全部已完成段（忽略 names）
        Returns:
            实际删除的段文件名列表
        """
        now = time.time()
        cur = Path(self._seg_path) if self._seg_path else None
        deleted = []
        with self._lock:
            candidates = sorted(self.dir.glob("seg_*.mp4"))
            for p in candidates:
                if cur is not None and p == cur:
                    continue
                if delete_all:
                    pass
                elif not names or p.name not in names:
                    continue
                try:
                    if now - p.stat().st_mtime < 2.0:
                        continue  # 刚收尾或仍在写的段，暂不提供删除
                    p.unlink()
                    thumb = p.with_suffix(".jpg")
                    if thumb.is_file():
                        thumb.unlink()
                    deleted.append(p.name)
                except OSError:
                    pass
        return deleted

    def list_segments(self):
        """返回已完成（可播放）的 mp4 段列表，新的在前；正在写的段 mtime 持续更新，暂不列出"""
        items = []
        now = time.time()
        for p in sorted(self.dir.glob("seg_*.mp4"), key=lambda x: x.stat().st_mtime, reverse=True):
            try:
                st = p.stat()
            except OSError:
                continue
            if now - st.st_mtime < 2.0:  # 还在写、moov 未收尾，暂不可播
                continue
            items.append({
                "name": p.name,
                "size": st.st_size,
                "start": int(st.st_ctime),
                "mtime": int(st.st_mtime),
                "has_thumb": p.with_suffix(".jpg").is_file(),
            })
        return items

    def total_size(self):
        """存储目录内录像总字节数（含正在写的段）"""
        total = 0
        for p in self.dir.glob("seg_*.mp4"):
            try:
                total += p.stat().st_size
            except OSError:
                pass
        return total

    def segment_exists(self, name):
        """校验段名合法且文件存在"""
        return bool(NAME_RE.match(name)) and (self.dir / name).is_file()

    def cleanup(self):
        """超过数据上限（1GB）时删最旧的 mp4 段，至少保留最新一段且不删正在写的段"""
        with self._lock:
            cur = Path(self._seg_path) if self._seg_path else None
            files = []
            for p in sorted(self.dir.glob("seg_*.mp4"), key=lambda x: x.stat().st_mtime):
                if cur is not None and p == cur:
                    continue
                try:
                    files.append((p, p.stat().st_size))
                except OSError:
                    pass
            total = self.total_size()
            while total > self.data_limit and len(files) > 0:
                old, size = files.pop(0)
                try:
                    old.unlink()
                    total -= size
                    thumb = old.with_suffix(".jpg")
                    if thumb.is_file():
                        thumb.unlink()
                except OSError:
                    pass

    def run(self, stop):
        """编码线程：以 30Hz 节拍把最新 JPEG 写入 ffmpeg 标准输入，到时轮换新段

        Args:
            stop: 停止事件
        """
        period = 1.0 / self.fps
        last_cleanup = 0.0
        try:
            while not stop.is_set():
                if self._hub is None:
                    stop.wait(0.5)
                    continue
                now = time.time()
                if self._proc is None or self._proc.poll() is not None:
                    if self._proc is not None:
                        self._proc.wait()
                        self._proc = None
                    try:
                        self._start_proc(now)
                    except Exception as exc:
                        print(f"[recorder] ffmpeg start failed: {exc}", flush=True)
                        stop.wait(2.0)
                        continue
                elif (now - self._seg_start) >= self.seg_seconds:
                    self._kill_proc()  # 到点收尾旧段 | 写 moov | → 立即开新段
                    try:
                        self._start_proc(now)
                    except Exception as exc:
                        print(f"[recorder] ffmpeg restart failed: {exc}", flush=True)
                        stop.wait(2.0)
                        continue
                jpeg = self._hub.latest()
                if jpeg is not None and self._proc and self._proc.poll() is None:
                    try:
                        self._proc.stdin.write(jpeg)
                        self._proc.stdin.flush()
                        if not self._seg_thumb_done:
                            self._save_thumb(jpeg)  # 每段首帧存缩略图 | 320px JPG | → 回放列表预览
                    except (BrokenPipeError, OSError):
                        self._kill_proc()
                if now - last_cleanup > 5.0:
                    last_cleanup = now
                    self.cleanup()
                sleep = period - (time.time() % period)
                stop.wait(min(max(sleep, 0.001), period))
        finally:
            self._kill_proc()
