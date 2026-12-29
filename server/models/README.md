# 模型说明

检测使用 **YOLOv8n (COCO 80 类)** 的 ONNX 导出权重，文件名固定为 `yolov8n.onnx`，放在本目录：

```text
server/models/yolov8n.onnx
```

- 本仓库**不附带 `.onnx` 权重**（约 12.3 MB，且权重遵循 Ultralytics AGPL-3.0 许可证）。
- 获取方式：直接运行 `./download_model.sh`（或手动下载）：
  - 默认源（Hugging Face）：https://huggingface.co/kshitijjjjjjjjjjjjjjjj/yolov8n-coco-onnx/resolve/main/yolov8n.onnx
  - 国内镜像：将脚本中的 `huggingface.co` 替换为 `hf-mirror.com` 即可。

也可以用自己的 YOLOv8 ONNX 模型（输入 `1×3×640×640`、输出 `1×84×8400`）替换该文件；若类别表不同，需同步修改 `core/detector.py` 中的 `COCO_NAMES` 与 `COCO_NAMES_ZH`。
