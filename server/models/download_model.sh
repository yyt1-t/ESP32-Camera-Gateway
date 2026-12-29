#!/data/data/com.termux/files/usr/bin/sh
# 下载 YOLOv8n ONNX 权重到当前 models 目录（在 Termux 中执行）
set -e
cd "$(dirname "$0")"
URL="https://huggingface.co/kshitijjjjjjjjjjjjjjjj/yolov8n-coco-onnx/resolve/main/yolov8n.onnx"
echo "Downloading yolov8n.onnx from $URL ..."
curl -L --fail -o yolov8n.onnx "$URL"
ls -lh yolov8n.onnx
