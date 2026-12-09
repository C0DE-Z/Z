"""Export YOLO26x-seg to an ONNX file that Z's OpenCV DNN backend can load.

Usage:
    pip install ultralytics onnx
    python tools/export_yolo26x_seg.py

Load the resulting yolo26x-seg.onnx with "Load YOLO" in the Detect tab.
Detections then carry real instance-segmentation outlines instead of boxes.
"""
from ultralytics import YOLO

model = YOLO("yolo26x-seg.pt")  # downloaded automatically
path = model.export(format="onnx", imgsz=640, opset=12, simplify=True, dynamic=False, end2end=False)
print(f"Exported: {path}")
