#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Facts about a YOLO ONNX model file read without loading the network:
// the class list stored in the model itself (Ultralytics exports write a
// `names` entry into the ONNX ModelProto.metadata_props), or a Darknet-style
// `<model>.names` file next to it. Nothing is guessed: when neither exists,
// `classNames` stays empty and the detector reports numbered classes.
struct YoloTensor {
    std::string name, precision;
    std::vector<std::string> dimensions;
    std::string describe() const;
};

struct YoloModelInfo {
    std::vector<YoloTensor> inputs, outputs;
    std::string incompatibility() const;
    std::string tensorSummary() const;
    std::string path;
    bool readable = false;
    bool validOnnx = false;
    std::string error;
    int64_t fileSize = 0;

    std::vector<std::string> classNames; // index = class id
    std::string classSource;             // "ONNX metadata (names)", "<file>.names", or empty
    std::string task;                    // metadata "task" (detect, segment, ...) when present
    bool endToEnd = false;               // Ultralytics one-to-one predictions with in-graph selection
    std::string description;             // metadata "description" when present
    std::string producer;                // ModelProto.producer_name
    int imageSize = 0;                   // metadata "imgsz" (first value) when present

    bool hasClassNames() const { return !classNames.empty(); }
};

namespace YoloModel {

// Reads the ONNX header fields and metadata. Inspects tensor signatures and skips
// the bodies of graph nodes and weights by length.
YoloModelInfo inspect(const std::string& path);

// Parses Ultralytics' names value: a Python dict literal such as
// "{0: 'person', 1: 'bicycle'}" (ids may be sparse or unordered) or a list
// "['a', 'b']". Returns names indexed by class id; missing ids become
// "class <id>". Empty when the text is not a recognised form.
std::vector<std::string> parseNames(const std::string& text);

// Display names for a model without class metadata: "class 0" ... .
std::vector<std::string> numberedClassNames(int count);

} // namespace YoloModel
