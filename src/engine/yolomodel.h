#pragma once

#include <cstdint>
#include <string>
#include <vector>

// leave classNames empty if the model does not provide labels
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
    bool endToEnd = false;               // ultralytics one-to-one predictions with in-graph selection
    std::string description;             // metadata "description" when present
    std::string producer;                // ModelProto.producer_name
    int imageSize = 0;                   // metadata "imgsz" (first value) when present

    bool hasClassNames() const { return !classNames.empty(); }
};

namespace YoloModel {

// reads the onnx header fields and metadata. inspects tensor signatures and skips
// the bodies of graph nodes and weights by length
YoloModelInfo inspect(const std::string& path);

// preserve sparse class IDs by filling gaps with numbered labels
std::vector<std::string> parseNames(const std::string& text);

// display names for a model without class metadata: "class 0" ... 
std::vector<std::string> numberedClassNames(int count);

} // namespace YoloModel
