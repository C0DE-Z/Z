#pragma once

#include "engine/ortruntime.h"
#include <array>

class YoloDirectML {
    // declaration order matters: initialize the api before constructing env
    OrtRuntime::AppendProvider append = OrtRuntime::directMl();
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "Z YOLO"};
    Ort::Session session{nullptr};
    Ort::MemoryInfo memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    std::string inputName;
    std::vector<std::string> names;
    std::vector<const char*> outputs;
    std::vector<Ort::Value> predictions;
    bool halfInput = false;
    cv::Mat halfBlob;

public:
    explicit YoloDirectML(const std::string& path) {
        Ort::SessionOptions options;
        options.DisableMemPattern().SetExecutionMode(ORT_SEQUENTIAL).SetIntraOpNumThreads(1);
        Ort::ThrowOnError(append(options, OrtRuntime::gpuIndex()));
        const std::filesystem::path model(std::u8string(path.begin(), path.end()));
        session = Ort::Session(env, model.c_str(), options);
        if (session.GetInputCount() != 1 || session.GetOutputCount() < 1 || session.GetOutputCount() > 2)
            throw std::runtime_error("Unsupported YOLO inputs/outputs");
        Ort::AllocatorWithDefaultOptions allocator;
        halfInput = session.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16;
        inputName = session.GetInputNameAllocated(0, allocator).get();
        for (size_t i = 0; i < session.GetOutputCount(); ++i)
            names.emplace_back(session.GetOutputNameAllocated(i, allocator).get());
        for (const auto& name : names) outputs.push_back(name.c_str());
    }

    // mat views remain valid through box selection and mask reconstruction
    void forward(cv::Mat& blob, cv::Mat& boxes, cv::Mat& prototypes) {
        const std::array<int64_t, 4> dims{1, 3, blob.size[2], blob.size[3]};
        // preserve the model's declared precision. only fp16 exports need conversion
        if (halfInput) blob.convertTo(halfBlob, CV_16F);
        auto input = halfInput ? Ort::Value::CreateTensor(memory, halfBlob.data, halfBlob.total() * halfBlob.elemSize(),
            dims.data(), dims.size(), ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16)
            : Ort::Value::CreateTensor<float>(memory, blob.ptr<float>(), blob.total(), dims.data(), dims.size());
        const char* inputKey = inputName.c_str();
        predictions = session.Run(Ort::RunOptions{nullptr}, &inputKey, &input, 1, outputs.data(), outputs.size());
        for (auto& tensor : predictions) {
            auto info = tensor.GetTensorTypeAndShapeInfo();
            const auto shape = info.GetShape();
            const bool half = info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16;
            if ((!half && info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) || shape.size() < 2 || shape.size() > 4 ||
                std::any_of(shape.begin(), shape.end(), [](auto d) { return d <= 0 || d > INT_MAX; }))
                throw std::runtime_error("Unsupported YOLO tensor layout");
            const std::vector<int> sizes(shape.begin(), shape.end());
            cv::Mat view(int(sizes.size()), sizes.data(), half ? CV_16F : CV_32F, tensor.GetTensorMutableRawData());
            auto& target = shape.size() == 4 ? prototypes : boxes;
            if (half) view.convertTo(target, CV_32F);
            else target = view;
        }
        if (boxes.empty() || (outputs.size() == 2 && prototypes.empty()))
            throw std::runtime_error("Missing YOLO predictions or mask prototypes");
    }
};
