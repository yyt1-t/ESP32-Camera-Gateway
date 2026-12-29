import io
import threading
import time

import numpy as np
from PIL import Image

try:
    import onnxruntime as ort
except ImportError:
    ort = None

import config

COCO_NAMES = [
    "person", "bicycle", "car", "motorcycle", "airplane", "bus", "train", "truck", "boat", "traffic light",
    "fire hydrant", "stop sign", "parking meter", "bench", "bird", "cat", "dog", "horse", "sheep", "cow",
    "elephant", "bear", "zebra", "giraffe", "backpack", "umbrella", "handbag", "tie", "suitcase", "frisbee",
    "skis", "snowboard", "sports ball", "kite", "baseball bat", "baseball glove", "skateboard", "surfboard",
    "tennis racket", "bottle", "wine glass", "cup", "fork", "knife", "spoon", "bowl", "banana", "apple",
    "sandwich", "orange", "broccoli", "carrot", "hot dog", "pizza", "donut", "cake", "chair", "couch",
    "potted plant", "bed", "dining table", "toilet", "tv", "laptop", "mouse", "remote", "keyboard", "cell phone",
    "microwave", "oven", "toaster", "sink", "refrigerator", "book", "clock", "vase", "scissors", "teddy bear",
    "hair drier", "toothbrush",
]

# 与 COCO_NAMES 一一对应的中文类别名（页面叠加与检测摘要均用中文）
COCO_NAMES_ZH = [
    "人", "自行车", "汽车", "摩托车", "飞机", "公交车", "火车", "卡车", "船", "交通灯",
    "消防栓", "停车标志", "停车计时器", "长椅", "鸟", "猫", "狗", "马", "羊", "牛",
    "大象", "熊", "斑马", "长颈鹿", "背包", "雨伞", "手提包", "领带", "行李箱", "飞盘",
    "滑雪板", "单板滑雪", "球", "风筝", "棒球棒", "棒球手套", "滑板", "冲浪板",
    "网球拍", "瓶子", "酒杯", "杯子", "叉子", "刀", "勺子", "碗", "香蕉", "苹果",
    "三明治", "橙子", "西兰花", "胡萝卜", "热狗", "披萨", "甜甜圈", "蛋糕", "椅子", "沙发",
    "盆栽", "床", "餐桌", "马桶", "电视", "笔记本电脑", "鼠标", "遥控器", "键盘", "手机",
    "微波炉", "烤箱", "烤面包机", "水槽", "冰箱", "书", "时钟", "花瓶", "剪刀", "泰迪熊",
    "吹风机", "牙刷",
]


class Detector:
    """YOLOv8n ONNX 目标检测：定时取最新帧推理，结果（含框坐标）供页面叠加显示"""

    def __init__(self, hub, model_path, conf=0.35, iou=0.45, interval=2.0, threads=3):
        self.hub = hub
        self.conf_thr = conf
        self.iou_thr = iou
        self.interval = interval
        self._lock = threading.Lock()
        self._items = []
        self._ts = 0.0
        self._latency_ms = 0.0
        self._sess = None
        self._in_name = None
        self._size = (640, 640)
        self._ok = False
        if ort is not None:
            try:
                so = ort.SessionOptions()
                so.intra_op_num_threads = threads
                so.inter_op_num_threads = 1
                self._sess = ort.InferenceSession(str(model_path), sess_options=so, providers=["CPUExecutionProvider"])  # 加载 ONNX 模型 | CPU 3 线程 | → 会话对象
                inp = self._sess.get_inputs()[0]
                self._in_name = inp.name
                shp = inp.shape
                if len(shp) == 4 and isinstance(shp[2], int) and isinstance(shp[3], int):
                    self._size = (shp[3], shp[2])
                self._ok = True
            except Exception as exc:
                print(f"[detector] load failed: {exc}", flush=True)

    def _infer(self, jpeg):
        """对单帧做 letterbox 预处理 + ONNX 推理 + NMS，返回检测项列表"""
        im = Image.open(io.BytesIO(jpeg)).convert("RGB")
        w, h = im.size
        sw, sh = self._size
        scale = min(sw / w, sh / h)
        nw, nh = int(round(w * scale)), int(round(h * scale))
        canvas = Image.new("RGB", (sw, sh), (114, 114, 114))
        px, py = (sw - nw) // 2, (sh - nh) // 2
        canvas.paste(im.resize((nw, nh)), (px, py))
        arr = (np.asarray(canvas, dtype=np.float32) / 255.0).transpose(2, 0, 1)[None]
        out = self._sess.run(None, {self._in_name: arr})[0][0].T  # (8400, 84)：cx,cy,w,h + 80 类分数
        scores = out[:, 4:]
        cls = scores.argmax(1)
        best = scores[np.arange(scores.shape[0]), cls]
        mask = best >= self.conf_thr
        if not mask.any():
            return []
        box = out[mask, :4]
        cls = cls[mask]
        best = best[mask]
        cx, cy, bw, bh = box[:, 0], box[:, 1], box[:, 2], box[:, 3]
        x1 = np.clip((cx - bw / 2 - px) / scale, 0, w)
        y1 = np.clip((cy - bh / 2 - py) / scale, 0, h)
        x2 = np.clip((cx + bw / 2 - px) / scale, 0, w)
        y2 = np.clip((cy + bh / 2 - py) / scale, 0, h)
        order = best.argsort()[::-1]
        keep = []
        while order.size > 0:
            i = order[0]
            keep.append(int(i))
            if order.size == 1:
                break
            rest = order[1:]
            xx1 = np.maximum(x1[i], x1[rest])
            yy1 = np.maximum(y1[i], y1[rest])
            xx2 = np.minimum(x2[i], x2[rest])
            yy2 = np.minimum(y2[i], y2[rest])
            inter = np.maximum(0.0, xx2 - xx1) * np.maximum(0.0, yy2 - yy1)
            area_i = (x2[i] - x1[i]) * (y2[i] - y1[i])
            area_r = (x2[rest] - x1[rest]) * (y2[rest] - y1[rest])
            iou = inter / np.maximum(1e-6, area_i + area_r - inter)
            order = rest[iou <= self.iou_thr]
        items = []
        for k in keep[:20]:
            c = int(cls[k])
            items.append({
                "cls": c,
                "name": COCO_NAMES[c] if c < len(COCO_NAMES) else str(c),
                "zh": COCO_NAMES_ZH[c] if c < len(COCO_NAMES_ZH) else str(c),
                "conf": round(float(best[k]), 2),
                "box": [int(x1[k]), int(y1[k]), int(x2[k] - x1[k]), int(y2[k] - y1[k])],
            })
        return items

    def run(self, stop):
        """检测线程：每 interval 秒对最新帧推理一次并保存结果

        Args:
            stop: 停止事件
        """
        while not stop.is_set():
            t0 = time.time()
            jpeg = self.hub.latest()
            if self._ok and jpeg is not None:
                try:
                    items = self._infer(jpeg)
                    with self._lock:
                        self._items = items
                        self._ts = time.time()
                        self._latency_ms = round((time.time() - t0) * 1000, 0)
                except Exception as exc:
                    print(f"[detector] infer failed: {exc}", flush=True)
            stop.wait(max(0.2, self.interval - (time.time() - t0)))

    def result(self):
        """返回最近一次检测结果（供 /api/detections 输出）"""
        with self._lock:
            return {"ts": self._ts, "latency_ms": self._latency_ms, "items": self._items, "enabled": self._ok}
