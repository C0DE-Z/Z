
from ultralytics import YOLO

model = YOLO("yolo26x-seg.pt") 
path = model.export(format="onnx", imgsz=640, opset=12, simplify=True, dynamic=False, end2end=False)
print(f"Exported: {path}")
