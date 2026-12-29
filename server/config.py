from pathlib import Path
import os

BASE_DIR = Path(__file__).resolve().parent
TEMPLATE_DIR = BASE_DIR / "web" / "templates"
STATIC_DIR = BASE_DIR / "web" / "static"
STORAGE_DIR = BASE_DIR / "storage"

# 可用环境变量覆盖：ESP32_URL=http://<设备IP>/stream CAM_PORT=8080
ESP32_DEFAULT_STREAM = os.environ.get("ESP32_URL", "http://192.168.1.100/stream")
HTTP_PORT = int(os.environ.get("CAM_PORT", "8080"))

# 变频推流策略
MOTION_THRESHOLD = 8.0      # 80x60 灰度平均差分阈值，超过视为有人/物体运动
MOTION_HOLD_S = 3.0         # 检测到运动后保持全速的秒数
STATIC_HOLD_S = 20.0        # 无人观看且静止超过该秒数后切节能低速
HEALTH_INTERVAL_S = 5.0     # 心跳轮询间隔（秒）


# 录像环形队列配额：2GB 空间规划，其中一半（1GB）存数据，一半留空
STORAGE_QUOTA_BYTES = 2 * 1024 ** 3
STORAGE_DATA_LIMIT = STORAGE_QUOTA_BYTES // 2
SEGMENT_SECONDS = 60
RECORD_FPS = 30
RECORD_CRF = 28
RECORD_PRESET = "veryfast"
RECORD_THREADS = 2

# YOLO 目标检测（ONNX Runtime CPU）
YOLO_MODEL = BASE_DIR / "models" / "yolov8n.onnx"
YOLO_CONF = 0.35
YOLO_IOU = 0.45
YOLO_INTERVAL_S = 2.0
YOLO_THREADS = 3
